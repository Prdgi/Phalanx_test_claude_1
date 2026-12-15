#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "phalanx/diagnostics.hpp"
#include "phalanx/instance.hpp"
#include "phalanx/instance_manager.hpp"

namespace {

using phalanx::Command;
using phalanx::Instance;
using phalanx::Module;
using phalanx::ModuleDefinition;
using phalanx::Priority;
using phalanx::Stage;
using phalanx::instance_manager::ChildDefinition;
using phalanx::instance_manager::InstanceManager;

// A log written from the workers of several instances and the calling thread alike.
class Log {
public:
    void add(std::string entry) {
        const std::scoped_lock lock{mutex_};
        entries_.push_back(std::move(entry));
    }

    [[nodiscard]] std::vector<std::string> entries() {
        const std::scoped_lock lock{mutex_};
        return entries_;
    }

private:
    std::mutex mutex_;
    std::vector<std::string> entries_;
};

std::string text(std::span<const std::byte> bytes) {
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

std::span<const std::byte> bytes(std::string_view value) {
    return std::as_bytes(std::span{value.data(), value.size()});
}

bool is_diagnostic(const Command& command) {
    return command.path.starts_with(phalanx::diagnostics_prefix);
}

// A module that logs every non-diagnostic command it sees in its instance as
// "<path> from <submitter>: <payload>".
ModuleDefinition watcher(std::string name, Log& log) {
    return {.name = std::move(name),
            .observers = {{Stage::Handle, "/", [&log](const Command& command) {
                               if (!is_diagnostic(command)) {
                                   log.add(std::string{command.path} + " from " +
                                           std::string{command.metadata.submitter} + ": " +
                                           text(command.payload));
                               }
                           }}}};
}

// A module that keeps its handle in `handle`, so the test can submit as it.
ModuleDefinition submitter(std::string name, std::optional<Module>& handle,
                           phalanx::Manifest manifest = {}) {
    return {.name = std::move(name), .manifest = manifest, .start = [&handle](Module& self) {
                handle = self;
            }};
}

bool accept_all(const Command&) {
    return true;
}

// The parent instance with an instance-manager running in it.
struct Parent {
    explicit Parent(Log& log, std::vector<ModuleDefinition> before_manager = {}) {
        instance.start_module(watcher("watcher", log));
        for (auto& module : before_manager) {
            instance.start_module(std::move(module));
        }
        instance.start_module(manager.definition({.priority_ceiling = Priority::VeryHigh}));
        instance.wait_until_idle();
    }

    Instance instance{{.workers = 1}};
    InstanceManager manager;
};

} // namespace

TEST_CASE("a parent spawns a child and sets its modules' priority ceilings", "[instances][spawn]") {
    Log parent_log;
    Parent parent{parent_log};
    std::optional<Module> low;
    std::vector<std::string> priorities;
    std::mutex priorities_mutex;

    auto& child = parent.manager.spawn(
        {.name = "world",
         .options = {.workers = 1},
         .parent_manifest = {.priority_ceiling = Priority::High},
         .modules = {submitter("low", low, {.priority_ceiling = Priority::Low}),
                     {.name = "priorities",
                      .observers = {{Stage::Handle, "/work", [&](const Command& command) {
                                         const std::scoped_lock lock{priorities_mutex};
                                         priorities.push_back(
                                             std::string{command.metadata.submitter} + " " +
                                             std::to_string(
                                                 static_cast<int>(command.metadata.priority)));
                                     }}}}}});

    REQUIRE(low.has_value());
    CHECK(child.name() == "world");
    CHECK(parent.manager.children() == std::vector<std::string>{"world"});
    CHECK(parent.manager.find("world") == &child);
    REQUIRE(low->submit("/work", {}, Priority::Immediate).accepted());
    child.instance().wait_until_idle();
    REQUIRE(child.parent().submit("/work", {}, Priority::Immediate).accepted());
    child.instance().wait_until_idle();

    const std::scoped_lock lock{priorities_mutex};
    CHECK(priorities ==
          std::vector<std::string>{"low " + std::to_string(static_cast<int>(Priority::Low)),
                                   "parent " + std::to_string(static_cast<int>(Priority::High))});
}

TEST_CASE("a child command reaches the parent only through the upward observer",
          "[instances][upward]") {
    Log parent_log;
    Parent parent{parent_log};
    std::optional<Module> player;

    auto& child = parent.manager.spawn({.name = "world",
                                        .options = {.workers = 1},
                                        .modules = {submitter("player", player)},
                                        .upward = {.accept = accept_all}});
    REQUIRE(player->submit("/local/move", bytes("north")).accepted());
    REQUIRE(player->submit("/parent/save", bytes("slot 1"), Priority::High).accepted());
    REQUIRE(player->submit("/parent", bytes("bare")).accepted());
    child.instance().wait_until_idle();
    parent.instance.wait_until_idle();

    CHECK(parent_log.entries() ==
          std::vector<std::string>{"/children/world/save from instance-manager: slot 1",
                                   "/children/world from instance-manager: bare"});
}

TEST_CASE("commands the parent sends down are not echoed back up", "[instances][upward]") {
    Log parent_log;
    Parent parent{parent_log};
    Log child_log;

    auto& child = parent.manager.spawn({.name = "world",
                                        .options = {.workers = 1},
                                        .modules = {watcher("child-watcher", child_log)},
                                        .upward = {.accept = accept_all}});
    REQUIRE(child.parent().submit("/parent/orders", bytes("hold")).accepted());
    child.instance().wait_until_idle();
    parent.instance.wait_until_idle();

    CHECK(child_log.entries() == std::vector<std::string>{"/parent/orders from parent: hold"});
    CHECK(parent_log.entries().empty());
}

TEST_CASE("the upward observer rejects commands it does not accept", "[instances][upward]") {
    Log parent_log;
    Parent parent{parent_log};
    std::optional<Module> player;
    Log marks;

    const auto only_save = [](const Command& command) { return command.path == "/parent/save"; };
    const ModuleDefinition audit{
        .name = "audit",
        .observers = {{Stage::Conclude, "/parent", [&marks](const Command& command) {
                           for (const auto& mark : command.context.failures()) {
                               marks.add(std::string{command.path} + ": " + mark.module + " " +
                                         mark.reason);
                           }
                       }}}};

    SECTION("with a filter, only what it accepts goes up") {
        auto& child =
            parent.manager.spawn({.name = "world",
                                  .options = {.workers = 1},
                                  .modules = {submitter("player", player), audit},
                                  .upward = {.child_path = "/parent", .accept = only_save}});
        REQUIRE(player->submit("/parent/save", bytes("ok")).accepted());
        REQUIRE(player->submit("/parent/shutdown", bytes("evil")).accepted());
        child.instance().wait_until_idle();
        parent.instance.wait_until_idle();

        CHECK(parent_log.entries() ==
              std::vector<std::string>{"/children/world/save from instance-manager: ok"});
        CHECK(marks.entries() ==
              std::vector<std::string>{"/parent/shutdown: parent " +
                                       std::string{phalanx::instance_manager::rejected_reason}});
    }

    SECTION("without a filter, nothing goes up") {
        auto& child = parent.manager.spawn({.name = "world",
                                            .options = {.workers = 1},
                                            .modules = {submitter("player", player), audit}});
        REQUIRE(player->submit("/parent/save", bytes("ok")).accepted());
        child.instance().wait_until_idle();
        parent.instance.wait_until_idle();

        CHECK(parent_log.entries().empty());
        CHECK(marks.entries().size() == 1);
    }

    SECTION("a filter that throws rejects the command") {
        auto& child = parent.manager.spawn({.name = "world",
                                            .options = {.workers = 1},
                                            .modules = {submitter("player", player), audit},
                                            .upward = {.accept = [](const Command&) -> bool {
                                                throw std::runtime_error("malformed");
                                            }}});
        REQUIRE(player->submit("/parent/save", bytes("ok")).accepted());
        child.instance().wait_until_idle();
        parent.instance.wait_until_idle();

        CHECK(parent_log.entries().empty());
        CHECK(marks.entries() == std::vector<std::string>{"/parent/save: parent malformed"});
    }
}

TEST_CASE("instances nest more than one level deep", "[instances][nesting]") {
    Log parent_log;
    Parent parent{parent_log};
    InstanceManager middle_manager;
    std::optional<Module> deep_player;

    auto& middle = parent.manager.spawn({.name = "region",
                                         .options = {.workers = 1},
                                         .modules = {middle_manager.definition()},
                                         .upward = {.accept = accept_all}});
    // The grandchild's accepted commands land on the middle child's own upward path, so they
    // travel on up to the top.
    auto& deep =
        middle_manager.spawn({.name = "town",
                              .options = {.workers = 1},
                              .modules = {submitter("player", deep_player)},
                              .upward = {.parent_path = "/parent/town", .accept = accept_all}});
    REQUIRE(deep_player->submit("/parent/hello", bytes("from below")).accepted());
    deep.instance().wait_until_idle();
    middle.instance().wait_until_idle();
    parent.instance.wait_until_idle();

    CHECK(
        parent_log.entries() ==
        std::vector<std::string>{"/children/region/town/hello from instance-manager: from below"});
}

TEST_CASE("stopping a parent stops its children first, deepest first", "[instances][stop]") {
    Log order;
    // Each instance logs when it begins stopping, and whether its parent still accepted a
    // command at that moment.
    const auto stopping_logger = [&order](std::string name) {
        return ModuleDefinition{.name = "stop-logger",
                                .instance_stopping = [&order, name](Module& self) {
                                    const bool up = self.submit("/parent/stopping", {}).accepted();
                                    order.add(name + (up ? " (sent up)" : ""));
                                }};
    };
    Log parent_log;
    // Started before the manager, so the manager's hook runs first: hooks run newest first.
    auto parent = std::make_unique<Parent>(
        parent_log, std::vector<ModuleDefinition>{stopping_logger("parent")});
    InstanceManager middle_manager;
    parent->manager.spawn({.name = "region",
                           .options = {.workers = 1},
                           .modules = {stopping_logger("region"), middle_manager.definition()},
                           .upward = {.accept = accept_all}});
    middle_manager.spawn({.name = "town",
                          .options = {.workers = 1},
                          .modules = {stopping_logger("town")},
                          .upward = {.parent_path = "/parent/town", .accept = accept_all}});

    parent->instance.stop();

    CHECK(order.entries() ==
          std::vector<std::string>{"town (sent up)", "region (sent up)", "parent (sent up)"});
    CHECK(parent->manager.children().empty());
    CHECK(middle_manager.children().empty());
    // Children that stopped first still reported upward before the parent refused anything.
    const auto reached = parent_log.entries();
    CHECK(std::count(reached.begin(), reached.end(),
                     "/children/region/stopping from instance-manager: ") == 1);
    CHECK(std::count(reached.begin(), reached.end(),
                     "/children/region/town/stopping from instance-manager: ") == 1);
    CHECK_THROWS_AS(parent->manager.spawn({.name = "late"}), std::logic_error);
}

TEST_CASE("stopping the instance-manager module stops its children", "[instances][stop]") {
    Log parent_log;
    Parent parent{parent_log};
    parent.manager.spawn({.name = "a", .options = {.workers = 1}});
    parent.manager.spawn({.name = "b", .options = {.workers = 1}});

    parent.instance.stop_module(phalanx::instance_manager::module_name);

    CHECK(parent.manager.children().empty());
    CHECK_THROWS_AS(parent.manager.spawn({.name = "c"}), std::logic_error);
}

TEST_CASE("a child can be stopped on its own, and names are checked", "[instances][spawn]") {
    Log parent_log;
    Parent parent{parent_log};
    parent.manager.spawn({.name = "a", .options = {.workers = 1}});
    parent.manager.spawn({.name = "b", .options = {.workers = 1}});

    CHECK_THROWS_AS(parent.manager.spawn({.name = "a"}), std::invalid_argument);
    CHECK_THROWS_AS(parent.manager.spawn({.name = ""}), std::invalid_argument);
    CHECK_THROWS_AS(parent.manager.spawn({.name = "x/y"}), std::invalid_argument);

    parent.manager.stop_child("a");

    CHECK(parent.manager.children() == std::vector<std::string>{"b"});
    CHECK(parent.manager.find("a") == nullptr);
    CHECK_THROWS_AS(parent.manager.stop_child("a"), std::invalid_argument);
}

TEST_CASE("a child whose module fails to start is not kept", "[instances][spawn]") {
    Log parent_log;
    Parent parent{parent_log};

    CHECK_THROWS_AS(
        parent.manager.spawn(
            {.name = "broken",
             .options = {.workers = 1},
             .modules = {{.name = "bad",
                          .start = [](Module&) { throw std::runtime_error("cannot start"); }}}}),
        std::runtime_error);

    CHECK(parent.manager.children().empty());
}

TEST_CASE("an instance-manager not running in an instance spawns nothing", "[instances][spawn]") {
    InstanceManager manager;

    CHECK_THROWS_AS(manager.spawn({.name = "orphan"}), std::logic_error);
}

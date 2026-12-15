#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <span>
#include <string>
#include <vector>

#include "phalanx/instance.hpp"

namespace {

using phalanx::Command;
using phalanx::ObserverDeclaration;
using phalanx::Stage;
using namespace std::chrono_literals;

// Long enough that a correct run never reaches it; short enough that a broken one fails fast.
constexpr auto patience = 5s;

// A one-way signal between threads that waits with a timeout, so a failing test cannot hang.
class Signal {
public:
    void raise() {
        {
            const std::scoped_lock lock{mutex_};
            raised_ = true;
        }
        changed_.notify_all();
    }

    [[nodiscard]] bool wait() {
        std::unique_lock lock{mutex_};
        return changed_.wait_for(lock, patience, [this] { return raised_; });
    }

private:
    std::mutex mutex_;
    std::condition_variable changed_;
    bool raised_ = false;
};

// A log written from workers and the calling thread alike.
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

std::span<const std::byte> no_payload() {
    return {};
}

std::vector<std::string> reasons_of(const Command& command) {
    std::vector<std::string> reasons;
    for (const auto& mark : command.context.failures()) {
        reasons.push_back(mark.module + ": " + mark.reason);
    }
    return reasons;
}

} // namespace

TEST_CASE("a module declares its observers as data in its definition", "[observers]") {
    phalanx::Instance instance{{.workers = 1}};
    Log log;
    auto note = [&](std::string entry) {
        return [&log, entry](const Command&) { log.add(entry); };
    };

    auto audit = instance.start_module({
        .name = "audit",
        .observers =
            {
                {.stage = Stage::Conclude, .path = "/work", .observer = note("audit conclude")},
                {.stage = Stage::Handle, .path = "/work", .observer = note("audit handle")},
            },
    });
    (void)instance.start_module({
        .name = "early",
        .observers = {{.stage = Stage::Handle,
                       .path = "/work",
                       .observer = note("early handle"),
                       .order = {.run_before = {"audit"}}}},
    });
    instance.wait_until_idle();

    (void)audit.submit("/work", no_payload());
    instance.wait_until_idle();

    CHECK(log.entries() ==
          std::vector<std::string>{"early handle", "audit handle", "audit conclude"});
}

TEST_CASE("a declaration can also be registered through the module's handle", "[observers]") {
    phalanx::Instance instance{{.workers = 1}};
    Log log;
    auto module = instance.add_module("module");
    instance.wait_until_idle();

    ObserverDeclaration declaration{.stage = Stage::Gate, .path = "/work"};
    declaration.observer = [&](const Command& command) { log.add(std::string{command.path}); };
    module.observe(declaration);

    (void)module.submit("/work/item", no_payload());
    instance.wait_until_idle();

    CHECK(log.entries() == std::vector<std::string>{"/work/item"});
}

TEST_CASE("declared observers are registered before the start hook runs", "[observers]") {
    phalanx::Instance instance{{.workers = 1}};
    Log log;

    auto module = instance.start_module({
        .name = "module",
        .observers = {{.stage = Stage::Handle,
                       .path = "/work",
                       .observer = [&](const Command&) { log.add("declared"); }}},
        .start =
            [&](phalanx::Module& self) {
                self.observe(Stage::Handle, "/work",
                             [&](const Command&) { log.add("from start hook"); });
            },
    });
    instance.wait_until_idle();

    (void)module.submit("/work", no_payload());
    instance.wait_until_idle();

    CHECK(log.entries() == std::vector<std::string>{"declared", "from start hook"});
}

TEST_CASE("an observer removed mid-stage is marked unavailable and the command carries on",
          "[observers]") {
    phalanx::Instance instance{{.workers = 1}};
    Signal started;
    Signal release;
    Log log;
    std::vector<std::string> reasons;

    auto first = instance.start_module({
        .name = "first",
        .observers = {{.stage = Stage::Handle,
                       .path = "/work",
                       .observer =
                           [&](const Command&) {
                               log.add("first");
                               started.raise();
                               (void)release.wait();
                           }}},
    });
    (void)instance.start_module({
        .name = "gone",
        .observers = {{.stage = Stage::Handle,
                       .path = "/work",
                       .observer = [&](const Command&) { log.add("gone"); }}},
    });
    (void)instance.start_module({
        .name = "after",
        .observers = {{.stage = Stage::Handle,
                       .path = "/work",
                       .observer = [&](const Command&) { log.add("after"); }},
                      {.stage = Stage::Conclude,
                       .path = "/work",
                       .observer = [&](const Command& command) { reasons = reasons_of(command); }}},
    });
    instance.wait_until_idle();

    (void)first.submit("/work", no_payload());
    REQUIRE(started.wait());
    (void)instance.stop_module("gone");
    release.raise();
    instance.wait_until_idle();

    CHECK(log.entries() == std::vector<std::string>{"first", "after"});
    CHECK(reasons == std::vector<std::string>{"gone: observer unavailable"});
}

TEST_CASE("an observer added mid-command takes part from the next stage", "[observers]") {
    phalanx::Instance instance{{.workers = 1}};
    Log log;
    auto late = instance.add_module("late");
    instance.wait_until_idle();

    bool added = false;
    late.observe(Stage::Gate, "/work", [&](const Command& command) {
        log.add("gate " + std::to_string(command.metadata.id.value));
        if (added) {
            return;
        }
        added = true;
        late.observe(Stage::Gate, "/work", [&](const Command& inner) {
            log.add("added gate " + std::to_string(inner.metadata.id.value));
        });
        late.observe(Stage::Prepare, "/work", [&](const Command& inner) {
            log.add("added prepare " + std::to_string(inner.metadata.id.value));
        });
    });

    const auto first = late.submit("/work", no_payload());
    instance.wait_until_idle();
    const auto second = late.submit("/work", no_payload());
    instance.wait_until_idle();

    const auto a = std::to_string(first.id.value);
    const auto b = std::to_string(second.id.value);
    CHECK(log.entries() == std::vector<std::string>{
                               "gate " + a,
                               "added prepare " + a,
                               "gate " + b,
                               "added gate " + b,
                               "added prepare " + b,
                           });
}

TEST_CASE("observers that already ran are not rerun when their module reloads mid-command",
          "[observers][reload]") {
    phalanx::Instance instance{{.workers = 1}};
    Log log;

    auto versioned = [&](const std::string& version) {
        auto note = [&log, version](std::string stage) {
            return [&log, version, stage](const Command&) { log.add(stage + " v" + version); };
        };
        return phalanx::ModuleDefinition{
            .name = "store",
            .version = version,
            .observers =
                {
                    {.stage = Stage::Gate, .path = "/work", .observer = note("gate")},
                    {.stage = Stage::Handle, .path = "/work", .observer = note("handle")},
                },
        };
    };

    (void)instance.start_module(versioned("1"));
    auto manager = instance.start_module({
        .name = "manager",
        .observers = {{.stage = Stage::Prepare,
                       .path = "/work",
                       .observer =
                           [&](const Command&) {
                               (void)instance.reload_module(versioned("2"));
                               log.add("reloaded");
                           }}},
    });
    instance.wait_until_idle();

    (void)manager.submit("/work", no_payload());
    instance.wait_until_idle();

    CHECK(log.entries() == std::vector<std::string>{"gate v1", "reloaded", "handle v2"});
}

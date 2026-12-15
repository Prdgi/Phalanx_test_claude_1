#include <catch2/catch_test_macros.hpp>

#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "phalanx/instance.hpp"

namespace {

using phalanx::Priority;
using phalanx::Stage;

std::span<const std::byte> bytes_of(std::string_view text) {
    return std::as_bytes(std::span{text.data(), text.size()});
}

std::string text_of(std::span<const std::byte> bytes) {
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

// Copies an entry as text, because a context's views are only valid during the call.
std::optional<std::string> entry_of(const phalanx::Context& context, std::string_view module,
                                    std::string_view name) {
    const auto value = context.read(module, name);
    if (!value) {
        return std::nullopt;
    }
    return text_of(*value);
}

// What one observer saw of a command, copied out of the call.
struct Seen {
    std::string path;
    std::string payload;
    phalanx::CommandId id;
    std::string submitter;
    Priority requested_priority = Priority::Normal;
    Priority priority = Priority::Normal;
    std::string serial_key;
    std::optional<phalanx::CommandId> follows;
    std::size_t depth = 0;
};

Seen see(const phalanx::Command& command) {
    const auto& metadata = command.metadata;
    return {std::string{command.path},
            text_of(command.payload),
            metadata.id,
            std::string{metadata.submitter},
            metadata.requested_priority,
            metadata.priority,
            std::string{metadata.serial_key},
            metadata.follows,
            metadata.follow_on_depth};
}

} // namespace

TEST_CASE("a follow-on is queued only after the original's Conclude stage", "[follow-on]") {
    phalanx::Instance instance{{.workers = 4}};
    auto game = instance.add_module("game");
    auto audit = instance.add_module("audit");

    std::mutex mutex;
    std::vector<std::string> events;
    auto record = [&](std::string event) {
        const std::scoped_lock lock{mutex};
        events.push_back(std::move(event));
    };

    game.observe(Stage::Gate, "/move", [&](const phalanx::Command& command) {
        command.context.attach_follow_on("/moved", "e4");
        record("gate");
    });
    audit.observe(Stage::Conclude, "/move", [&](const phalanx::Command&) { record("conclude"); });
    audit.observe(Stage::Gate, "/moved", [&](const phalanx::Command& command) {
        record("follow-on " + text_of(command.payload));
    });

    game.submit("/move", {});
    instance.wait_until_idle();

    CHECK(events == std::vector<std::string>{"gate", "conclude", "follow-on e4"});
}

TEST_CASE("a follow-on inherits the original's metadata and records its id", "[follow-on]") {
    phalanx::Instance instance{{.workers = 1}};
    auto host = instance.add_module("host", {.priority_ceiling = Priority::High});
    auto game = instance.add_module("game");
    auto audit = instance.add_module("audit");
    instance.wait_until_idle(); // Let the module start diagnostic pass.

    std::vector<Seen> seen;
    game.observe(Stage::Handle, "/move", [](const phalanx::Command& command) {
        command.context.attach_follow_on("/moved", "e4");
    });
    audit.observe(Stage::Handle, "/",
                  [&](const phalanx::Command& command) { seen.push_back(see(command)); });

    const auto submission = host.submit("/move", bytes_of("e2e4"), Priority::VeryHigh, "player-1");
    instance.wait_until_idle();

    REQUIRE(seen.size() == 2);
    const Seen& original = seen[0];
    const Seen& follow_on = seen[1];

    CHECK(original.id == submission.id);
    CHECK_FALSE(original.follows.has_value());
    CHECK(original.depth == 0);

    CHECK(follow_on.path == "/moved");
    CHECK(follow_on.payload == "e4");
    CHECK(follow_on.id != original.id);
    CHECK(follow_on.submitter == "game");
    CHECK(follow_on.follows == original.id);
    CHECK(follow_on.depth == 1);
    CHECK(follow_on.requested_priority == Priority::VeryHigh);
    CHECK(follow_on.priority == Priority::High);
    CHECK(follow_on.serial_key == "player-1");
}

TEST_CASE("a follow-on's context starts empty with a read-only copy of the original's",
          "[follow-on]") {
    phalanx::Instance instance{{.workers = 1}};
    auto game = instance.add_module("game");
    auto audit = instance.add_module("audit");

    bool submitted_has_original = true;
    game.observe(Stage::Gate, "/move", [&](const phalanx::Command& command) {
        submitted_has_original = command.context.original() != nullptr;
        command.context.write(phalanx::result_entry, "draft");
        command.context.attach_follow_on("/moved", "");
    });
    game.observe(Stage::Handle, "/move", [](const phalanx::Command& command) {
        command.context.write(phalanx::result_entry, "check");
    });
    audit.observe(Stage::Handle, "/move",
                  [](const phalanx::Command&) { throw std::runtime_error("disk full"); });

    std::optional<std::string> own_result;
    std::optional<std::string> original_result;
    std::optional<std::string> after_write;
    std::vector<std::string> original_failures;
    game.observe(Stage::Handle, "/moved", [&](const phalanx::Command& command) {
        own_result = entry_of(command.context, "game", phalanx::result_entry);
        const phalanx::Context* original = command.context.original();
        REQUIRE(original != nullptr);
        original_result = entry_of(*original, "game", phalanx::result_entry);
        for (const auto& mark : original->failures()) {
            original_failures.push_back(mark.module + ": " + mark.reason);
        }
        // Writing the same entry in the follow-on leaves the original's copy unchanged.
        command.context.write(phalanx::result_entry, "mate");
        after_write = entry_of(*original, "game", phalanx::result_entry);
    });

    game.submit("/move", {});
    instance.wait_until_idle();

    STATIC_REQUIRE(std::is_same_v<decltype(std::declval<phalanx::Context&>().original()),
                                  const phalanx::Context*>);
    CHECK_FALSE(submitted_has_original);
    CHECK_FALSE(own_result.has_value());
    CHECK(original_result == "check");
    CHECK(original_failures == std::vector<std::string>{"audit: disk full"});
    CHECK(after_write == "check");
}

TEST_CASE("several follow-ons are queued in attach order, even if the observer then throws",
          "[follow-on]") {
    phalanx::Instance instance{{.workers = 1}};
    auto game = instance.add_module("game");
    auto audit = instance.add_module("audit");

    game.observe(Stage::Prepare, "/move", [](const phalanx::Command& command) {
        command.context.attach_follow_on("/moved", "first");
    });
    audit.observe(Stage::Handle, "/move", [](const phalanx::Command& command) {
        command.context.attach_follow_on("/logged", "second");
        throw std::runtime_error("late failure");
    });

    std::vector<std::string> seen;
    audit.observe(Stage::Handle, "/moved", [&](const phalanx::Command& command) {
        seen.push_back(std::string{command.metadata.submitter} + " " + text_of(command.payload));
    });
    audit.observe(Stage::Handle, "/logged", [&](const phalanx::Command& command) {
        seen.push_back(std::string{command.metadata.submitter} + " " + text_of(command.payload));
    });

    game.submit("/move", {});
    instance.wait_until_idle();

    CHECK(seen == std::vector<std::string>{"game first", "audit second"});
}

TEST_CASE("a chain beyond the depth limit is refused with a failure mark", "[follow-on]") {
    phalanx::Instance instance{{.workers = 1}};
    auto loop = instance.add_module("loop");

    std::size_t runs = 0;
    std::size_t deepest = 0;
    std::vector<phalanx::FailureMark> last_marks;
    loop.observe(Stage::Handle, "/again", [&](const phalanx::Command& command) {
        ++runs;
        deepest = command.metadata.follow_on_depth;
        command.context.attach_follow_on("/again", "");
    });
    loop.observe(Stage::Conclude, "/again", [&](const phalanx::Command& command) {
        const auto marks = command.context.failures();
        last_marks.assign(marks.begin(), marks.end());
    });

    loop.submit("/again", {});
    instance.wait_until_idle();

    CHECK(runs == phalanx::follow_on_depth_limit + 1);
    CHECK(deepest == phalanx::follow_on_depth_limit);
    REQUIRE(last_marks.size() == 1);
    CHECK(last_marks[0].module == "loop");
    CHECK(last_marks[0].stage == Stage::Handle);
    CHECK(last_marks[0].reason.find("depth limit") != std::string::npos);
}

TEST_CASE("a follow-on on the reserved diagnostics path is refused with a failure mark",
          "[follow-on]") {
    phalanx::Instance instance{{.workers = 1}};
    auto game = instance.add_module("game");

    std::size_t diagnostics_from_game = 0;
    std::vector<std::string> reasons;
    game.observe(Stage::Handle, "/move", [](const phalanx::Command& command) {
        command.context.attach_follow_on("/phalanx/failure", "forged");
    });
    game.observe(Stage::Conclude, "/move", [&](const phalanx::Command& command) {
        for (const auto& mark : command.context.failures()) {
            reasons.push_back(mark.reason);
        }
    });
    game.observe(Stage::Handle, "/phalanx", [&](const phalanx::Command& command) {
        if (command.metadata.submitter == "game") {
            ++diagnostics_from_game;
        }
    });

    game.submit("/move", {});
    instance.wait_until_idle();

    REQUIRE(reasons.size() == 1);
    CHECK(reasons[0].find("reserved") != std::string::npos);
    CHECK(diagnostics_from_game == 0);
}

TEST_CASE("a follow-on is not refused by a full queue", "[follow-on]") {
    phalanx::Instance instance{{.workers = 1, .queue_capacity = 1}};
    auto game = instance.add_module("game");
    instance.wait_until_idle(); // Let the module start diagnostic pass.

    bool filler_accepted = false;
    bool second_refused = false;
    std::vector<std::string> ran;
    game.observe(Stage::Handle, "/move", [&](const phalanx::Command& command) {
        filler_accepted = game.submit("/filler", {}).accepted();
        second_refused = !game.submit("/filler", {}).accepted();
        command.context.attach_follow_on("/moved", "");
    });
    game.observe(Stage::Handle, "/moved",
                 [&](const phalanx::Command&) { ran.emplace_back("moved"); });
    game.observe(Stage::Handle, "/filler",
                 [&](const phalanx::Command&) { ran.emplace_back("filler"); });

    game.submit("/move", {});
    instance.wait_until_idle();

    CHECK(filler_accepted);
    CHECK(second_refused);
    CHECK(ran == std::vector<std::string>{"filler", "moved"});
}

TEST_CASE("follow-ons still waiting at stop are handed over with their origin", "[follow-on]") {
    std::vector<phalanx::UnstartedCommand> handed;
    phalanx::CommandId original_id;
    {
        phalanx::Instance instance{{.workers = 1}};
        auto game = instance.add_module("game");
        instance.set_handover(
            [&](std::vector<phalanx::UnstartedCommand> commands) { handed = std::move(commands); });

        std::mutex mutex;
        std::condition_variable released;
        bool running = false;
        bool release = false;
        game.observe(Stage::Handle, "/move", [&](const phalanx::Command& command) {
            command.context.write("note", "kept");
            command.context.attach_follow_on("/moved", "e4");
            std::unique_lock lock{mutex};
            running = true;
            released.notify_all();
            released.wait(lock, [&] { return release; });
        });

        original_id = game.submit("/move", {}).id;
        {
            std::unique_lock lock{mutex};
            released.wait(lock, [&] { return running; });
        }
        std::thread stopper{[&] { instance.stop(); }};
        // Let stop() refuse new submissions before the original finishes.
        while (game.submit("/probe", {}).accepted()) {
        }
        {
            const std::scoped_lock lock{mutex};
            release = true;
        }
        released.notify_all();
        stopper.join();
    }

    std::vector<phalanx::UnstartedCommand> follow_ons;
    for (auto& command : handed) {
        if (command.follows) {
            follow_ons.push_back(std::move(command));
        }
    }
    REQUIRE(follow_ons.size() == 1);
    const auto& follow_on = follow_ons[0];
    CHECK(follow_on.path == "/moved");
    CHECK(text_of(follow_on.payload) == "e4");
    CHECK(follow_on.follows == original_id);
    CHECK(follow_on.follow_on_depth == 1);
    REQUIRE(follow_on.original_context != nullptr);
    CHECK(entry_of(*follow_on.original_context, "game", "note") == "kept");
}

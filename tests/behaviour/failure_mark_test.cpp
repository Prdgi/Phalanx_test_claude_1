#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "phalanx/instance.hpp"

namespace {

using phalanx::Stage;

// Submits and waits for the command to finish, so each test sees one command at a time.
void submit(phalanx::Instance& instance, phalanx::Module& module, std::string_view path) {
    module.submit(path, std::span<const std::byte>{});
    instance.wait_until_idle();
}

// Copies the marks an observer saw, because a command's views are only valid during the call.
std::vector<phalanx::FailureMark> copy_of(std::span<const phalanx::FailureMark> failures) {
    return {failures.begin(), failures.end()};
}

} // namespace

TEST_CASE("an exception thrown by an observer does not escape the framework", "[failure]") {
    phalanx::Instance instance;
    auto chat = instance.add_module("chat");

    chat.observe(Stage::Handle, "/chat",
                 [](const phalanx::Command&) { throw std::runtime_error("broken"); });

    CHECK_NOTHROW(submit(instance, chat, "/chat"));
}

TEST_CASE("the failure mark records which observer failed and why", "[failure]") {
    phalanx::Instance instance;
    auto chat = instance.add_module("chat");
    auto audit = instance.add_module("audit");

    chat.observe(Stage::Prepare, "/chat",
                 [](const phalanx::Command&) { throw std::runtime_error("bad payload"); });

    std::vector<phalanx::FailureMark> seen;
    // A root observer also receives the failure diagnostic, so keep only the original's marks.
    audit.observe(Stage::Conclude, "/", [&](const phalanx::Command& command) {
        if (command.path == "/chat/say") {
            seen = copy_of(command.context.failures());
        }
    });

    submit(instance, chat, "/chat/say");

    REQUIRE(seen.size() == 1);
    CHECK(seen[0].module == "chat");
    CHECK(seen[0].stage == Stage::Prepare);
    CHECK(seen[0].path == "/chat");
    CHECK(seen[0].reason == "bad payload");
}

TEST_CASE("remaining observers still run after one fails", "[failure]") {
    phalanx::Instance instance;
    auto chat = instance.add_module("chat");

    std::vector<std::string> ran;
    chat.observe(Stage::Handle, "/chat", [&](const phalanx::Command&) {
        ran.push_back("first");
        throw std::runtime_error("first failed");
    });
    chat.observe(Stage::Handle, "/chat",
                 [&](const phalanx::Command&) { ran.push_back("second in stage"); });
    chat.observe(Stage::Conclude, "/chat",
                 [&](const phalanx::Command&) { ran.push_back("later stage"); });

    submit(instance, chat, "/chat");

    CHECK(ran == std::vector<std::string>{"first", "second in stage", "later stage"});
}

TEST_CASE("a later observer can read the failure mark, an earlier one cannot", "[failure]") {
    phalanx::Instance instance;
    auto chat = instance.add_module("chat");

    std::vector<std::size_t> marks_seen;
    auto count_marks = [&](const phalanx::Command& command) {
        marks_seen.push_back(command.context.failures().size());
    };
    chat.observe(Stage::Gate, "/chat", count_marks);
    chat.observe(Stage::Handle, "/chat", [&](const phalanx::Command& command) {
        count_marks(command);
        throw std::runtime_error("handle failed");
    });
    chat.observe(Stage::Handle, "/chat", count_marks);
    chat.observe(Stage::Conclude, "/chat", count_marks);

    submit(instance, chat, "/chat");

    // Gate saw none; the failing observer did not see its own mark; both later ones saw it.
    CHECK(marks_seen == std::vector<std::size_t>{0, 0, 1, 1});
}

TEST_CASE("failure marks accumulate in the order observers failed", "[failure]") {
    phalanx::Instance instance;
    auto first = instance.add_module("first");
    auto second = instance.add_module("second");
    auto audit = instance.add_module("audit");

    first.observe(Stage::Gate, "/x",
                  [](const phalanx::Command&) { throw std::runtime_error("gate"); });
    second.observe(Stage::Handle, "/x",
                   [](const phalanx::Command&) { throw std::runtime_error("handle"); });

    std::vector<phalanx::FailureMark> seen;
    audit.observe(Stage::Conclude, "/x", [&](const phalanx::Command& command) {
        seen = copy_of(command.context.failures());
    });

    submit(instance, first, "/x");

    REQUIRE(seen.size() == 2);
    CHECK(seen[0].module == "first");
    CHECK(seen[0].reason == "gate");
    CHECK(seen[1].module == "second");
    CHECK(seen[1].reason == "handle");
}

TEST_CASE("an exception that is not a std::exception is still caught and marked", "[failure]") {
    phalanx::Instance instance;
    auto chat = instance.add_module("chat");

    chat.observe(Stage::Handle, "/chat", [](const phalanx::Command&) { throw 42; });

    std::vector<phalanx::FailureMark> seen;
    chat.observe(Stage::Conclude, "/chat", [&](const phalanx::Command& command) {
        seen = copy_of(command.context.failures());
    });

    CHECK_NOTHROW(submit(instance, chat, "/chat"));
    REQUIRE(seen.size() == 1);
    CHECK(seen[0].module == "chat");
    CHECK_FALSE(seen[0].reason.empty());
}

TEST_CASE("failure marks belong to one command and do not carry into the next", "[failure]") {
    phalanx::Instance instance;
    auto chat = instance.add_module("chat");

    bool fail = true;
    chat.observe(Stage::Handle, "/chat", [&](const phalanx::Command&) {
        if (fail) {
            throw std::runtime_error("once");
        }
    });

    std::vector<std::size_t> marks_seen;
    chat.observe(Stage::Conclude, "/chat", [&](const phalanx::Command& command) {
        marks_seen.push_back(command.context.failures().size());
    });

    submit(instance, chat, "/chat");
    fail = false;
    submit(instance, chat, "/chat");

    CHECK(marks_seen == std::vector<std::size_t>{1, 0});
}

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstddef>
#include <string>
#include <vector>

#include "phalanx/instance.hpp"

namespace {

// What an observer saw, copied out because a command's views are only valid during the call.
struct ReceivedCommand {
    std::string path;
    std::vector<std::byte> payload;
    phalanx::CommandId id;
    std::string submitter;
};

ReceivedCommand copy_of(const phalanx::Command& command) {
    return {std::string{command.path},
            {command.payload.begin(), command.payload.end()},
            command.metadata.id,
            std::string{command.metadata.submitter}};
}

std::vector<std::byte> payload_of(std::string_view text) {
    std::vector<std::byte> bytes;
    for (char c : text) {
        bytes.push_back(static_cast<std::byte>(c));
    }
    return bytes;
}

} // namespace

TEST_CASE("a submitted command reaches the Handle observer on its exact path", "[command]") {
    phalanx::Instance instance;
    auto chat = instance.add_module("chat");
    auto client = instance.add_module("client");

    std::vector<ReceivedCommand> received;
    chat.observe(phalanx::Stage::Handle, "/chat/say",
                 [&](const phalanx::Command& command) { received.push_back(copy_of(command)); });

    client.submit("/chat/say", payload_of("hello"));
    instance.wait_until_idle();

    REQUIRE(received.size() == 1);
    CHECK(received[0].path == "/chat/say");
}

TEST_CASE("an observer on another path does not receive the command", "[command]") {
    phalanx::Instance instance;
    auto chat = instance.add_module("chat");

    int calls = 0;
    chat.observe(phalanx::Stage::Handle, "/chat/whisper",
                 [&](const phalanx::Command&) { ++calls; });

    chat.submit("/chat/say", payload_of("hello"));
    instance.wait_until_idle();

    CHECK(calls == 0);
}

TEST_CASE("the framework stamps each command's metadata with a unique id and its submitting module",
          "[command][metadata]") {
    phalanx::Instance instance;
    auto chat = instance.add_module("chat");
    auto client = instance.add_module("client");
    auto bot = instance.add_module("bot");

    std::vector<ReceivedCommand> received;
    chat.observe(phalanx::Stage::Handle, "/chat/say",
                 [&](const phalanx::Command& command) { received.push_back(copy_of(command)); });

    const auto first = client.submit("/chat/say", payload_of("one")).id;
    instance.wait_until_idle();
    const auto second = bot.submit("/chat/say", payload_of("two")).id;
    instance.wait_until_idle();

    REQUIRE(received.size() == 2);
    CHECK(received[0].submitter == "client");
    CHECK(received[1].submitter == "bot");
    CHECK(received[0].id == first);
    CHECK(received[1].id == second);
    CHECK(first != second);
}

TEST_CASE("a command with no matching observer is not an error", "[command]") {
    phalanx::Instance instance;
    auto client = instance.add_module("client");

    phalanx::Submission submission;
    REQUIRE_NOTHROW(submission = client.submit("/nobody/listens", payload_of("hello")));
    CHECK(submission.accepted());
    REQUIRE_NOTHROW(instance.wait_until_idle());
}

TEST_CASE("the payload reaches the observer unchanged and uninterpreted", "[command][payload]") {
    phalanx::Instance instance;
    auto store = instance.add_module("store");

    // Not text, not terminated, includes zero bytes: the framework must not care.
    const std::array<std::byte, 6> payload{std::byte{0x00}, std::byte{0xFF}, std::byte{0x7B},
                                           std::byte{0x00}, std::byte{0x80}, std::byte{0x0A}};

    std::vector<ReceivedCommand> received;
    store.observe(phalanx::Stage::Handle, "/store/put",
                  [&](const phalanx::Command& command) { received.push_back(copy_of(command)); });

    store.submit("/store/put", payload);
    instance.wait_until_idle();

    REQUIRE(received.size() == 1);
    CHECK(received[0].payload == std::vector<std::byte>(payload.begin(), payload.end()));
}

TEST_CASE("module names are unique within an instance", "[module]") {
    phalanx::Instance instance;
    instance.add_module("chat");

    CHECK_THROWS_AS(instance.add_module("chat"), std::invalid_argument);
}

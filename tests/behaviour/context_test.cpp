#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "phalanx/instance.hpp"

namespace {

using phalanx::Stage;

// Submits and waits for the command to finish, so each test sees one command at a time.
void submit(phalanx::Instance& instance, phalanx::Module& module, std::string_view path,
            std::string_view payload = {}) {
    module.submit(path, std::as_bytes(std::span{payload.data(), payload.size()}));
    instance.wait_until_idle();
}

// Copies an entry as text, because a context's views are only valid during the call.
std::optional<std::string> text_of(const phalanx::Context& context, std::string_view module,
                                   std::string_view name) {
    const auto value = context.read(module, name);
    if (!value) {
        return std::nullopt;
    }
    return std::string{reinterpret_cast<const char*>(value->data()), value->size()};
}

} // namespace

TEST_CASE("observers cannot modify the payload", "[context]") {
    // The payload is a view of const bytes inside a command observers only receive as const.
    using Payload = decltype(phalanx::Command::payload);
    STATIC_REQUIRE(std::is_const_v<typename Payload::element_type>);
    STATIC_REQUIRE(std::is_invocable_v<phalanx::Observer, const phalanx::Command&>);

    phalanx::Instance instance;
    auto chat = instance.add_module("chat");

    std::vector<std::string> seen;
    auto copy_payload = [&](const phalanx::Command& command) {
        seen.emplace_back(reinterpret_cast<const char*>(command.payload.data()),
                          command.payload.size());
    };
    chat.observe(Stage::Gate, "/chat", copy_payload);
    chat.observe(Stage::Conclude, "/chat", copy_payload);

    submit(instance, chat, "/chat", "hello");

    CHECK(seen == std::vector<std::string>{"hello", "hello"});
}

TEST_CASE("an observer can write an entry that later observers read", "[context]") {
    phalanx::Instance instance;
    auto chat = instance.add_module("chat");
    auto audit = instance.add_module("audit");

    std::vector<std::optional<std::string>> seen;
    auto read_entry = [&](const phalanx::Command& command) {
        seen.push_back(text_of(command.context, "chat", "said"));
    };
    audit.observe(Stage::Gate, "/chat", read_entry);
    chat.observe(Stage::Prepare, "/chat",
                 [](const phalanx::Command& command) { command.context.write("said", "hi"); });
    audit.observe(Stage::Handle, "/chat", read_entry);
    audit.observe(Stage::Conclude, "/chat", read_entry);

    submit(instance, chat, "/chat");

    REQUIRE(seen.size() == 3);
    CHECK_FALSE(seen[0].has_value());
    CHECK(seen[1] == "hi");
    CHECK(seen[2] == "hi");
}

TEST_CASE("entries hold bytes the framework does not interpret", "[context]") {
    phalanx::Instance instance;
    auto chat = instance.add_module("chat");

    const std::vector<std::byte> written{std::byte{0}, std::byte{0xff}, std::byte{7}};
    std::vector<std::byte> seen;
    chat.observe(Stage::Handle, "/chat",
                 [&](const phalanx::Command& command) { command.context.write("raw", written); });
    chat.observe(Stage::Conclude, "/chat", [&](const phalanx::Command& command) {
        if (const auto value = command.context.read("chat", "raw")) {
            seen.assign(value->begin(), value->end());
        }
    });

    submit(instance, chat, "/chat");

    CHECK(seen == written);
}

TEST_CASE("only the writing module can change its entry", "[context]") {
    phalanx::Instance instance;
    auto chat = instance.add_module("chat");
    auto other = instance.add_module("other");

    std::optional<std::string> chat_entry;
    std::optional<std::string> other_entry;
    chat.observe(Stage::Prepare, "/chat",
                 [](const phalanx::Command& command) { command.context.write("note", "chat's"); });
    // Writing the same name from another module makes that module's own entry.
    other.observe(Stage::Handle, "/chat", [](const phalanx::Command& command) {
        command.context.write("note", "other's");
    });
    other.observe(Stage::Conclude, "/chat", [&](const phalanx::Command& command) {
        chat_entry = text_of(command.context, "chat", "note");
        other_entry = text_of(command.context, "other", "note");
    });

    submit(instance, chat, "/chat");

    CHECK(chat_entry == "chat's");
    CHECK(other_entry == "other's");
}

TEST_CASE("the writing module can replace its own entry", "[context]") {
    phalanx::Instance instance;
    auto chat = instance.add_module("chat");

    std::optional<std::string> seen;
    chat.observe(Stage::Prepare, "/chat",
                 [](const phalanx::Command& command) { command.context.write("count", "1"); });
    // A second observer of the same module, on a deeper path, changes the same entry.
    chat.observe(Stage::Handle, "/chat/say",
                 [](const phalanx::Command& command) { command.context.write("count", "2"); });
    chat.observe(Stage::Conclude, "/chat", [&](const phalanx::Command& command) {
        seen = text_of(command.context, "chat", "count");
    });

    submit(instance, chat, "/chat/say");

    CHECK(seen == "2");
}

TEST_CASE("the result entry holds a module's main outcome by convention", "[context]") {
    STATIC_REQUIRE(phalanx::result_entry == "result");

    phalanx::Instance instance;
    auto dice = instance.add_module("dice");
    auto log = instance.add_module("log");

    std::optional<std::string> outcome;
    dice.observe(Stage::Handle, "/dice/roll", [](const phalanx::Command& command) {
        command.context.write(phalanx::result_entry, "6");
    });
    log.observe(Stage::Conclude, "/dice", [&](const phalanx::Command& command) {
        outcome = text_of(command.context, "dice", phalanx::result_entry);
    });

    submit(instance, dice, "/dice/roll");

    CHECK(outcome == "6");
}

TEST_CASE("an entry with an empty name is refused and marked as a failure", "[context]") {
    phalanx::Instance instance;
    auto chat = instance.add_module("chat");

    std::size_t marks = 0;
    chat.observe(Stage::Handle, "/chat",
                 [](const phalanx::Command& command) { command.context.write("", "x"); });
    chat.observe(Stage::Conclude, "/chat", [&](const phalanx::Command& command) {
        marks = command.context.failures().size();
    });

    submit(instance, chat, "/chat");

    CHECK(marks == 1);
}

TEST_CASE("the context belongs to one command and starts empty for the next", "[context]") {
    phalanx::Instance instance;
    auto chat = instance.add_module("chat");

    bool write = true;
    std::vector<bool> present;
    chat.observe(Stage::Handle, "/chat", [&](const phalanx::Command& command) {
        if (write) {
            command.context.write("once", "x");
        }
    });
    chat.observe(Stage::Conclude, "/chat", [&](const phalanx::Command& command) {
        present.push_back(command.context.read("chat", "once").has_value());
    });

    submit(instance, chat, "/chat");
    write = false;
    submit(instance, chat, "/chat");

    CHECK(present == std::vector<bool>{true, false});
}

TEST_CASE("a reader can find every module that wrote an entry of one name", "[context]") {
    phalanx::Instance instance;
    auto rules = instance.add_module("rules");
    auto scores = instance.add_module("scores");
    auto reader = instance.add_module("reader");

    rules.observe(Stage::Handle, "/turn", [](const phalanx::Command& command) {
        command.context.write(phalanx::result_entry, "legal");
        command.context.write("note", "checked");
    });
    scores.observe(Stage::Handle, "/turn", [](const phalanx::Command& command) {
        command.context.write(phalanx::result_entry, "10");
    });
    // Rewriting an entry keeps the module's place.
    rules.observe(Stage::Handle, "/turn", [](const phalanx::Command& command) {
        command.context.write(phalanx::result_entry, "still legal");
    });

    std::vector<std::string> writers;
    std::vector<std::string> nobody;
    reader.observe(Stage::Conclude, "/turn", [&](const phalanx::Command& command) {
        for (const auto module : command.context.writers(phalanx::result_entry)) {
            writers.emplace_back(module);
        }
        for (const auto module : command.context.writers("missing")) {
            nobody.emplace_back(module);
        }
    });

    submit(instance, reader, "/turn");

    CHECK(writers == std::vector<std::string>{"rules", "scores"});
    CHECK(nobody.empty());
}

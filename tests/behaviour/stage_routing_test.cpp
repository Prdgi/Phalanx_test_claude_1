#include <catch2/catch_test_macros.hpp>

#include <cstddef>
#include <span>
#include <string>
#include <vector>

#include "phalanx/instance.hpp"

namespace {

using phalanx::Stage;

// Records the order observers run in, by a label each observer is given.
struct RunLog {
    std::vector<std::string> entries;

    phalanx::Observer record(std::string label) {
        return
            [this, label = std::move(label)](const phalanx::Command&) { entries.push_back(label); };
    }
};

// Submits and waits for the command to finish, so each test sees one command at a time.
void submit(phalanx::Instance& instance, phalanx::Module& module, std::string_view path) {
    module.submit(path, std::span<const std::byte>{});
    instance.wait_until_idle();
}

} // namespace

TEST_CASE("an observer on a path receives commands for its whole subtree", "[routing]") {
    phalanx::Instance instance;
    auto chat = instance.add_module("chat");

    RunLog log;
    chat.observe(Stage::Handle, "/chat", log.record("/chat"));

    submit(instance, chat, "/chat");
    submit(instance, chat, "/chat/say");
    submit(instance, chat, "/chat/say/loud");

    CHECK(log.entries == std::vector<std::string>{"/chat", "/chat", "/chat"});
}

TEST_CASE("an observer on the root path receives every command", "[routing]") {
    phalanx::Instance instance;
    auto audit = instance.add_module("audit");
    instance.wait_until_idle(); // Let the module start diagnostic pass.

    RunLog log;
    audit.observe(Stage::Conclude, "/", log.record("root"));

    submit(instance, audit, "/chat/say");
    submit(instance, audit, "/store");

    CHECK(log.entries == std::vector<std::string>{"root", "root"});
}

TEST_CASE("subtree matching is by whole path segments", "[routing]") {
    phalanx::Instance instance;
    auto chat = instance.add_module("chat");

    RunLog log;
    chat.observe(Stage::Handle, "/chat", log.record("/chat"));
    chat.observe(Stage::Handle, "/chat/say", log.record("/chat/say"));

    submit(instance, chat, "/chatter");
    submit(instance, chat, "/chat/sayings");

    CHECK(log.entries == std::vector<std::string>{"/chat"});
}

TEST_CASE("an observer on a descendant does not receive commands for its ancestor", "[routing]") {
    phalanx::Instance instance;
    auto chat = instance.add_module("chat");

    RunLog log;
    chat.observe(Stage::Handle, "/chat/say", log.record("/chat/say"));

    submit(instance, chat, "/chat");

    CHECK(log.entries.empty());
}

TEST_CASE("path segments are literal, never patterns", "[routing]") {
    phalanx::Instance instance;
    auto chat = instance.add_module("chat");

    RunLog log;
    chat.observe(Stage::Handle, "/chat/*", log.record("star"));
    chat.observe(Stage::Handle, "/chat/?", log.record("question"));

    submit(instance, chat, "/chat/say");
    CHECK(log.entries.empty());

    submit(instance, chat, "/chat/*");
    CHECK(log.entries == std::vector<std::string>{"star"});
}

TEST_CASE("stages run in the fixed order Gate, Prepare, Handle, Conclude", "[stages]") {
    phalanx::Instance instance;
    auto chat = instance.add_module("chat");

    RunLog log;
    // Registered out of order on purpose.
    chat.observe(Stage::Conclude, "/chat", log.record("Conclude"));
    chat.observe(Stage::Handle, "/chat", log.record("Handle"));
    chat.observe(Stage::Gate, "/chat", log.record("Gate"));
    chat.observe(Stage::Prepare, "/chat", log.record("Prepare"));

    submit(instance, chat, "/chat");

    CHECK(log.entries == std::vector<std::string>{"Gate", "Prepare", "Handle", "Conclude"});
}

TEST_CASE("within a stage, ancestor observers run before descendant observers", "[stages]") {
    phalanx::Instance instance;
    auto chat = instance.add_module("chat");
    instance.wait_until_idle(); // Let the module start diagnostic pass.

    RunLog log;
    // Registered deepest first on purpose.
    chat.observe(Stage::Handle, "/chat/say/loud", log.record("/chat/say/loud"));
    chat.observe(Stage::Handle, "/chat/say", log.record("/chat/say"));
    chat.observe(Stage::Handle, "/chat", log.record("/chat"));
    chat.observe(Stage::Handle, "/", log.record("/"));

    submit(instance, chat, "/chat/say/loud");

    CHECK(log.entries == std::vector<std::string>{"/", "/chat", "/chat/say", "/chat/say/loud"});
}

TEST_CASE("stage order outranks path depth", "[stages]") {
    phalanx::Instance instance;
    auto chat = instance.add_module("chat");
    instance.wait_until_idle(); // Let the module start diagnostic pass.

    RunLog log;
    chat.observe(Stage::Prepare, "/", log.record("Prepare at root"));
    chat.observe(Stage::Gate, "/chat/say/loud", log.record("Gate deep"));

    submit(instance, chat, "/chat/say/loud");

    CHECK(log.entries == std::vector<std::string>{"Gate deep", "Prepare at root"});
}

TEST_CASE("observers at the same depth and stage run in registration order", "[stages]") {
    phalanx::Instance instance;
    auto first = instance.add_module("first");
    auto second = instance.add_module("second");

    RunLog log;
    second.observe(Stage::Handle, "/chat", log.record("second"));
    first.observe(Stage::Handle, "/chat", log.record("first"));

    submit(instance, first, "/chat");

    CHECK(log.entries == std::vector<std::string>{"second", "first"});
}

TEST_CASE("run-before puts an observer ahead of the named module's observers", "[stages][order]") {
    phalanx::Instance instance;
    auto store = instance.add_module("store");
    auto cache = instance.add_module("cache");

    RunLog log;
    store.observe(Stage::Handle, "/data", log.record("store"));
    cache.observe(Stage::Handle, "/data", log.record("cache"), {.run_before = {"store"}});

    submit(instance, store, "/data");

    CHECK(log.entries == std::vector<std::string>{"cache", "store"});
}

TEST_CASE("run-after puts an observer behind the named module's observers", "[stages][order]") {
    phalanx::Instance instance;
    auto store = instance.add_module("store");
    auto index = instance.add_module("index");

    RunLog log;
    index.observe(Stage::Handle, "/data", log.record("index"), {.run_after = {"store"}});
    store.observe(Stage::Handle, "/data", log.record("store"));

    submit(instance, store, "/data");

    CHECK(log.entries == std::vector<std::string>{"store", "index"});
}

TEST_CASE("run-before and run-after chain across several modules", "[stages][order]") {
    phalanx::Instance instance;
    auto a = instance.add_module("a");
    auto b = instance.add_module("b");
    auto c = instance.add_module("c");

    RunLog log;
    // Wanted order: a, b, c. Registered in reverse with constraints from both sides.
    c.observe(Stage::Handle, "/x", log.record("c"), {.run_after = {"b"}});
    b.observe(Stage::Handle, "/x", log.record("b"));
    a.observe(Stage::Handle, "/x", log.record("a"), {.run_before = {"b"}});

    submit(instance, a, "/x");

    CHECK(log.entries == std::vector<std::string>{"a", "b", "c"});
}

TEST_CASE("run-before and run-after do not cross stages or outrank path depth", "[stages][order]") {
    phalanx::Instance instance;
    auto parent = instance.add_module("parent");
    auto child = instance.add_module("child");

    RunLog log;
    // Asks to run before "parent", but it is deeper, and in Handle while parent's Gate
    // observer is in an earlier stage.
    child.observe(Stage::Handle, "/a/b", log.record("child"), {.run_before = {"parent"}});
    parent.observe(Stage::Handle, "/a", log.record("parent handle"));
    parent.observe(Stage::Gate, "/a/b", log.record("parent gate"));

    submit(instance, parent, "/a/b");

    CHECK(log.entries == std::vector<std::string>{"parent gate", "parent handle", "child"});
}

TEST_CASE("an ordering cycle still runs every observer once", "[stages][order]") {
    phalanx::Instance instance;
    auto a = instance.add_module("a");
    auto b = instance.add_module("b");

    RunLog log;
    a.observe(Stage::Handle, "/x", log.record("a"), {.run_before = {"b"}});
    b.observe(Stage::Handle, "/x", log.record("b"), {.run_before = {"a"}});

    submit(instance, a, "/x");

    // A cycle cannot be honoured; registration order breaks it.
    CHECK(log.entries == std::vector<std::string>{"a", "b"});
}

TEST_CASE("an ordering constraint naming an absent module is ignored", "[stages][order]") {
    phalanx::Instance instance;
    auto a = instance.add_module("a");

    RunLog log;
    a.observe(Stage::Handle, "/x", log.record("a"), {.run_after = {"nobody"}});

    submit(instance, a, "/x");

    CHECK(log.entries == std::vector<std::string>{"a"});
}

TEST_CASE("an observer registered during a stage runs in a later stage of the same command",
          "[stages]") {
    phalanx::Instance instance;
    auto late = instance.add_module("late");

    RunLog log;
    late.observe(Stage::Gate, "/x", [&](const phalanx::Command&) {
        log.entries.push_back("gate");
        late.observe(Stage::Handle, "/x", log.record("handle"));
    });

    submit(instance, late, "/x");

    CHECK(log.entries == std::vector<std::string>{"gate", "handle"});
}

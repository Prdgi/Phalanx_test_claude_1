#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <mutex>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "phalanx/instance.hpp"

namespace {

using phalanx::Stage;

// Collects what diagnostic observers saw, copied because a command's views end with the call.
struct Seen {
    std::mutex mutex;
    std::vector<phalanx::FailureDiagnostic> failures;
    std::vector<phalanx::RefusalDiagnostic> refusals;
    std::vector<std::string> submitters;
    std::vector<phalanx::Priority> priorities;
};

void watch_failures(phalanx::Module& module, Seen& seen) {
    module.observe(Stage::Handle, std::string{phalanx::failure_diagnostic_path},
                   [&](const phalanx::Command& command) {
                       const std::scoped_lock lock{seen.mutex};
                       if (auto diagnostic = phalanx::read_failure_diagnostic(command)) {
                           seen.failures.push_back(*diagnostic);
                       }
                       seen.submitters.emplace_back(command.metadata.submitter);
                       seen.priorities.push_back(command.metadata.priority);
                   });
}

void watch_refusals(phalanx::Module& module, Seen& seen) {
    module.observe(Stage::Handle, std::string{phalanx::refusal_diagnostic_path},
                   [&](const phalanx::Command& command) {
                       const std::scoped_lock lock{seen.mutex};
                       if (auto diagnostic = phalanx::read_refusal_diagnostic(command)) {
                           seen.refusals.push_back(*diagnostic);
                       }
                       seen.submitters.emplace_back(command.metadata.submitter);
                   });
}

void fail_with(phalanx::Module& module, Stage stage, std::string path, std::string reason) {
    module.observe(stage, std::move(path),
                   [reason](const phalanx::Command&) { throw std::runtime_error(reason); });
}

std::span<const std::byte> no_payload() {
    return {};
}

} // namespace

TEST_CASE("a failure mark produces a diagnostic naming the command, observer and reason",
          "[diagnostics]") {
    phalanx::Instance instance;
    auto chat = instance.add_module("chat");
    auto log = instance.add_module("log");
    Seen seen;
    watch_failures(log, seen);
    fail_with(chat, Stage::Prepare, "/chat", "bad payload");

    const auto submission = chat.submit("/chat/say", no_payload());
    instance.wait_until_idle();

    REQUIRE(seen.failures.size() == 1);
    const auto& diagnostic = seen.failures[0];
    CHECK(diagnostic.command == submission.id);
    CHECK(diagnostic.command_path == "/chat/say");
    CHECK(diagnostic.mark.module == "chat");
    CHECK(diagnostic.mark.stage == Stage::Prepare);
    CHECK(diagnostic.mark.path == "/chat");
    CHECK(diagnostic.mark.reason == "bad payload");
    CHECK(seen.submitters == std::vector<std::string>{std::string{phalanx::framework_submitter}});
}

TEST_CASE("each failure mark produces its own diagnostic", "[diagnostics]") {
    phalanx::Instance instance;
    auto chat = instance.add_module("chat");
    auto log = instance.add_module("log");
    Seen seen;
    watch_failures(log, seen);
    fail_with(chat, Stage::Gate, "/x", "gate");
    fail_with(chat, Stage::Handle, "/x", "handle");

    chat.submit("/x", no_payload());
    instance.wait_until_idle();

    REQUIRE(seen.failures.size() == 2);
    std::vector<std::string> reasons{seen.failures[0].mark.reason, seen.failures[1].mark.reason};
    std::sort(reasons.begin(), reasons.end());
    CHECK(reasons == std::vector<std::string>{"gate", "handle"});
}

TEST_CASE("a failure diagnostic is queued at the priority of the failed command", "[diagnostics]") {
    phalanx::Instance instance;
    auto urgent = instance.add_module("urgent", {.priority_ceiling = phalanx::Priority::High});
    auto log = instance.add_module("log");
    Seen seen;
    watch_failures(log, seen);
    fail_with(urgent, Stage::Handle, "/x", "broken");

    urgent.submit("/x", no_payload(), phalanx::Priority::Immediate);
    instance.wait_until_idle();

    // Requested Immediate, clamped to the High ceiling; the diagnostic follows the clamp.
    CHECK(seen.priorities == std::vector<phalanx::Priority>{phalanx::Priority::High});
}

TEST_CASE("a module cannot submit under the reserved prefix", "[diagnostics]") {
    phalanx::Instance instance;
    auto rogue = instance.add_module("rogue");

    bool forged_ran = false;
    rogue.observe(Stage::Handle, std::string{phalanx::failure_diagnostic_path},
                  [&](const phalanx::Command& command) {
                      if (command.metadata.submitter == "rogue") {
                          forged_ran = true;
                      }
                  });

    for (const std::string path : {"/phalanx", "/phalanx/failure", "/phalanx/anything/else"}) {
        const auto submission = rogue.submit(path, no_payload());
        CHECK_FALSE(submission.accepted());
        CHECK(submission.reason == phalanx::RefusalReason::ReservedPath);
    }
    instance.wait_until_idle();

    CHECK_FALSE(forged_ran);
}

TEST_CASE("a path that only starts with the prefix's letters is not reserved", "[diagnostics]") {
    phalanx::Instance instance;
    auto app = instance.add_module("app");

    CHECK(app.submit("/phalanxes", no_payload()).accepted());
    instance.wait_until_idle();
}

TEST_CASE("a refused submission produces a refusal diagnostic", "[diagnostics]") {
    phalanx::Instance instance;
    auto rogue = instance.add_module("rogue");
    auto log = instance.add_module("log");
    Seen seen;
    watch_refusals(log, seen);

    rogue.submit("/phalanx/failure", no_payload());
    instance.wait_until_idle();

    REQUIRE(seen.refusals.size() == 1);
    CHECK(seen.refusals[0].module == "rogue");
    CHECK(seen.refusals[0].path == "/phalanx/failure");
    CHECK(seen.refusals[0].reason == phalanx::RefusalReason::ReservedPath);
    CHECK(seen.submitters == std::vector<std::string>{std::string{phalanx::framework_submitter}});
}

TEST_CASE("diagnostics are observed like any other command", "[diagnostics]") {
    phalanx::Instance instance;
    auto chat = instance.add_module("chat");
    auto audit = instance.add_module("audit");
    fail_with(chat, Stage::Handle, "/chat", "broken");

    // Every stage runs, ancestors first, and a root observer receives diagnostics too.
    std::vector<std::string> log;
    std::mutex mutex;
    auto record = [&](std::string entry) {
        return [&, entry](const phalanx::Command& command) {
            if (command.path == phalanx::failure_diagnostic_path) {
                const std::scoped_lock lock{mutex};
                log.push_back(entry);
            }
        };
    };
    audit.observe(Stage::Conclude, "/phalanx/failure", record("conclude failure"));
    audit.observe(Stage::Gate, "/phalanx/failure", record("gate failure"));
    audit.observe(Stage::Gate, "/phalanx", record("gate prefix"));
    audit.observe(Stage::Gate, "/", record("gate root"));

    chat.submit("/chat", no_payload());
    instance.wait_until_idle();

    CHECK(log ==
          std::vector<std::string>{"gate root", "gate prefix", "gate failure", "conclude failure"});
}

TEST_CASE("a failing diagnostic observer is marked but emits no further diagnostic",
          "[diagnostics]") {
    phalanx::Instance instance;
    auto chat = instance.add_module("chat");
    auto log = instance.add_module("log");
    fail_with(chat, Stage::Handle, "/chat", "first");
    fail_with(log, Stage::Handle, std::string{phalanx::diagnostics_prefix}, "observer broke");

    std::vector<std::size_t> marks;
    log.observe(Stage::Conclude, std::string{phalanx::failure_diagnostic_path},
                [&](const phalanx::Command& command) {
                    marks.push_back(command.context.failures().size());
                });

    chat.submit("/chat", no_payload());
    instance.wait_until_idle();

    // One diagnostic for the original failure, carrying the diagnostic observer's own mark.
    CHECK(marks == std::vector<std::size_t>{1});
}

TEST_CASE("a failure reason with line breaks and backslashes reads back unchanged",
          "[diagnostics]") {
    phalanx::Instance instance;
    auto chat = instance.add_module("chat");
    auto log = instance.add_module("log");
    Seen seen;
    watch_failures(log, seen);
    const std::string reason = "line one\nline two \\ and \\n literally";
    fail_with(chat, Stage::Handle, "/chat", reason);

    chat.submit("/chat", no_payload());
    instance.wait_until_idle();

    REQUIRE(seen.failures.size() == 1);
    CHECK(seen.failures[0].mark.reason == reason);
}

TEST_CASE("no module may take the framework's submitter name", "[diagnostics]") {
    phalanx::Instance instance;
    CHECK_THROWS_AS(instance.add_module(std::string{phalanx::framework_submitter}),
                    std::invalid_argument);
}

TEST_CASE("only the framework's diagnostics are read as diagnostics", "[diagnostics]") {
    phalanx::Instance instance;
    auto someone = instance.add_module("someone");

    // A command needs a context, which only the framework makes, so forge the diagnostic path
    // and submitter inside an observer, reusing the real command's context.
    bool read_failure = true;
    bool read_refusal = true;
    someone.observe(Stage::Handle, "/x", [&](const phalanx::Command& real) {
        const phalanx::Metadata metadata{.id = phalanx::CommandId{1},
                                         .submitter = "someone",
                                         .serial_key = {},
                                         .follows = {},
                                         .follow_on_depth = 0};
        const phalanx::Command forged{phalanx::failure_diagnostic_path, {}, metadata, real.context};
        read_failure = phalanx::read_failure_diagnostic(forged).has_value();
        read_refusal = phalanx::read_refusal_diagnostic(forged).has_value();
    });

    someone.submit("/x", std::span<const std::byte>{});
    instance.wait_until_idle();

    CHECK_FALSE(read_failure);
    CHECK_FALSE(read_refusal);
}

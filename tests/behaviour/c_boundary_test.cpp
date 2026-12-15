#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "phalanx/c/host.hpp"
#include "phalanx/c/phalanx.h"
#include "phalanx/c/wrapper.hpp"
#include "phalanx/instance.hpp"

// The plain C module in c_module.c.
extern "C" {
extern phalanx_command c_module_last_command;
extern phalanx_status c_module_stale_status;
extern int c_module_releases;
std::uint64_t c_module_install(const phalanx_api* table, phalanx_module* module);
int c_module_submit(phalanx_module* module, const char* payload);
}

namespace {

using phalanx::Stage;

std::span<const std::byte> bytes_of(std::string_view text) {
    return std::as_bytes(std::span{text.data(), text.size()});
}

std::string text_of(std::span<const std::byte> bytes) {
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

template <typename Context>
std::string entry_of(const Context& context, std::string_view module, std::string_view name) {
    const auto value = context.read(module, name);
    return value ? text_of(*value) : std::string{"<none>"};
}

/// What a module's observers saw, line by line, compared across the native API and the
/// wrapper.
struct Trace {
    std::mutex mutex;
    std::vector<std::string> lines;

    void add(std::string line) {
        const std::scoped_lock lock{mutex};
        lines.push_back(std::move(line));
    }
};

/// A compiled-in module written once against the framework's own names. It is installed
/// unchanged on a phalanx::Module and on a phalanx::boundary::Module, so the same code runs
/// directly and through the C boundary.
template <typename Module> void install_tally(Module& module, Trace& trace) {
    module.observe(Stage::Gate, "/score", [&trace](const auto& command) {
        trace.add("gate " + text_of(command.payload));
        if (text_of(command.payload) == "bad") {
            throw std::runtime_error("bad score");
        }
    });
    module.observe(Stage::Prepare, "/score", [](const auto& command) {
        command.context.write(phalanx::result_entry, command.payload);
    });
    module.observe(Stage::Handle, "/score", [&trace](const auto& command) {
        trace.add("handle " + entry_of(command.context, "tally", "result") + " from " +
                  std::string{command.metadata.submitter} + " depth " +
                  std::to_string(command.metadata.follow_on_depth));
        try {
            command.context.write("", "nameless");
        } catch (const std::invalid_argument& error) {
            trace.add(std::string{"refused: "} + error.what());
        }
        command.context.attach_follow_on("/score/done", "ok");
    });
    module.observe(Stage::Conclude, "/score", [&trace](const auto& command) {
        for (const auto& mark : command.context.failures()) {
            trace.add("saw mark " + mark.module + " " + mark.path + " " + mark.reason);
        }
        if (text_of(command.payload) == "mark") {
            command.context.mark_failure("marked on purpose");
        }
    });
    module.observe(Stage::Handle, "/score/done", [&trace](const auto& command) {
        const auto* original = command.context.original();
        trace.add("done " + text_of(command.payload) + " follows " +
                  (command.metadata.follows ? "yes" : "no") + " depth " +
                  std::to_string(command.metadata.follow_on_depth) + " original result " +
                  (original ? entry_of(*original, "tally", "result") : "<no original>") +
                  " original marks " +
                  (original ? std::to_string(original->failures().size()) : "-"));
    });
}

/// Records every failure mark a /score command carries once its stages are done.
void install_audit(phalanx::Module& audit, Trace& trace) {
    audit.observe(Stage::Conclude, "/score",
                  [&trace](const phalanx::Command& command) {
                      for (const auto& mark : command.context.failures()) {
                          trace.add("audit " + mark.module + " stage " +
                                    std::to_string(static_cast<int>(mark.stage)) + " " +
                                    mark.reason);
                      }
                  },
                  {.run_after = {"tally"}});
}

template <typename Module>
void run_scores(phalanx::Instance& instance, Module& tally, Trace& trace) {
    for (const std::string_view score : {"7", "bad", "mark"}) {
        const auto submission = tally.submit("/score", bytes_of(score));
        // Traced once idle: tracing straight after submit would race the worker's own lines.
        instance.wait_until_idle();
        trace.add(std::string{"accepted "} + (submission.accepted() ? "yes" : "no"));
    }
}

} // namespace

TEST_CASE("a compiled-in module works unchanged through the wrapper", "[c-boundary]") {
    Trace native;
    {
        phalanx::Instance instance{{.workers = 1}};
        auto tally = instance.add_module("tally");
        auto audit = instance.add_module("audit");
        install_tally(tally, native);
        install_audit(audit, native);
        instance.wait_until_idle();
        run_scores(instance, tally, native);
    }

    Trace wrapped;
    {
        phalanx::Instance instance{{.workers = 1}};
        auto tally = phalanx::wrap(instance.add_module("tally"));
        auto audit = instance.add_module("audit");
        install_tally(tally, wrapped);
        install_audit(audit, wrapped);
        instance.wait_until_idle();
        run_scores(instance, tally, wrapped);
    }

    CHECK(wrapped.lines == native.lines);
    // The scenario reached every surface: entries, follow-ons, metadata, both kinds of mark.
    const auto has = [&](std::string_view line) {
        return std::find(wrapped.lines.begin(), wrapped.lines.end(), line) != wrapped.lines.end();
    };
    CHECK(has("handle 7 from tally depth 0"));
    CHECK(has("refused: a context entry needs a name"));
    CHECK(has("done ok follows yes depth 1 original result 7 original marks 0"));
    CHECK(has("saw mark tally /score bad score"));
    CHECK(has("audit tally stage 0 bad score"));
    CHECK(has("audit tally stage 3 marked on purpose"));
    CHECK(has("done ok follows yes depth 1 original result mark original marks 1"));
}

TEST_CASE("modules declare the boundary version they were built for", "[c-boundary]") {
    phalanx::Instance instance;

    CHECK(phalanx::boundary_supported(PHALANX_BOUNDARY_VERSION));
    CHECK_FALSE(phalanx::boundary_supported(PHALANX_BOUNDARY_VERSION + 1));

    SECTION("the framework refuses an unsupported version") {
        auto module = instance.add_module("future");
        CHECK_THROWS_AS(phalanx::open_boundary(module, PHALANX_BOUNDARY_VERSION + 1),
                        std::invalid_argument);
    }

    SECTION("the wrapper refuses a table for another version") {
        auto module = instance.add_module("past");
        const phalanx::BoundaryHandle handle =
            phalanx::open_boundary(module, PHALANX_BOUNDARY_VERSION);
        phalanx_api other = *handle.api;
        other.boundary_version = PHALANX_BOUNDARY_VERSION + 1;
        CHECK_THROWS_AS((phalanx::boundary::Module{&other, handle.module}), std::invalid_argument);
    }

    SECTION("the opened table reports the version it implements") {
        auto module = instance.add_module("present");
        const phalanx::BoundaryHandle handle =
            phalanx::open_boundary(module, PHALANX_BOUNDARY_VERSION);
        CHECK(handle.api->boundary_version == PHALANX_BOUNDARY_VERSION);
        const phalanx_string name = handle.api->module_name(handle.module);
        CHECK(std::string_view{name.data, name.size} == "present");
        handle.api->release_module(handle.module);
    }
}

TEST_CASE("a module written in C crosses the boundary", "[c-boundary]") {
    phalanx::Instance instance{{.workers = 1}};
    c_module_releases = 0;
    c_module_last_command = {};
    const phalanx::BoundaryHandle c =
        phalanx::open_boundary(instance.add_module("c"), PHALANX_BOUNDARY_VERSION);
    const std::uint64_t id = c_module_install(c.api, c.module);
    REQUIRE(id != 0);

    Trace trace;
    auto reader = instance.add_module("reader");
    reader.observe(Stage::Conclude, "/echo", [&trace](const phalanx::Command& command) {
        std::string marks;
        for (const auto& mark : command.context.failures()) {
            marks += " " + mark.module + ":" + mark.reason;
        }
        trace.add(entry_of(command.context, "c", "echo") + " by " +
                  entry_of(command.context, "c", "submitter") + marks);
    });
    instance.wait_until_idle();

    REQUIRE(c_module_submit(c.module, "hello") != 0);
    instance.wait_until_idle();
    REQUIRE(c_module_submit(c.module, "fail") != 0);
    instance.wait_until_idle();

    CHECK(trace.lines == std::vector<std::string>{"hello by c", "fail by c c:asked to fail"});

    SECTION("a command handle expires when its observer call returns") {
        phalanx_string path{};
        CHECK(c.api->path(c_module_last_command, &path) == PHALANX_EXPIRED);
        // The second call found the first call's handle expired too.
        CHECK(c_module_stale_status == PHALANX_EXPIRED);
        const phalanx_string message = c.api->last_error();
        CHECK(std::string_view{message.data, message.size}.find("expired") !=
              std::string_view::npos);
    }

    SECTION("unregistering releases the observer and stops its calls") {
        CHECK(c.api->unobserve(c.module, id) == PHALANX_OK);
        CHECK(c_module_releases == 1);
        CHECK(c.api->unobserve(c.module, id) == PHALANX_NOT_FOUND);
        REQUIRE(c_module_submit(c.module, "again") != 0);
        instance.wait_until_idle();
        CHECK(trace.lines.back() == "<none> by <none>");
    }

    SECTION("stopping the module releases its observers") {
        c.api->release_module(c.module);
        instance.stop_module("c");
        CHECK(c_module_releases == 1);
        return;
    }

    c.api->release_module(c.module);
}

TEST_CASE("a stopped module's handle registers and submits nothing", "[c-boundary]") {
    phalanx::Instance instance;
    auto wrapped = phalanx::wrap(instance.add_module("gone"));
    instance.wait_until_idle();
    instance.stop_module("gone");

    const auto submission = wrapped.submit("/anything", bytes_of("x"));
    CHECK_FALSE(submission.accepted());
    CHECK(submission.reason == phalanx::RefusalReason::ModuleStopped);
    CHECK_THROWS_AS(wrapped.observe(Stage::Handle, "/", [](const auto&) {}), std::logic_error);
}

TEST_CASE("an observer can mark a failure without throwing", "[c-boundary][failure]") {
    phalanx::Instance instance{{.workers = 1}};
    auto checker = instance.add_module("checker");
    auto audit = instance.add_module("audit");

    std::vector<std::size_t> seen_by_self;
    std::vector<phalanx::FailureMark> seen_after;
    std::size_t diagnostics = 0;
    checker.observe(Stage::Prepare, "/check", [&](const phalanx::Command& command) {
        command.context.mark_failure("first");
        command.context.mark_failure("second");
        seen_by_self.push_back(command.context.failures().size());
        throw std::runtime_error("thrown");
    });
    audit.observe(Stage::Handle, "/check", [&](const phalanx::Command& command) {
        seen_after.assign(command.context.failures().begin(), command.context.failures().end());
    });
    audit.observe(Stage::Handle, std::string{phalanx::failure_diagnostic_path},
                  [&](const phalanx::Command&) { ++diagnostics; });
    instance.wait_until_idle();

    checker.submit("/check/now", bytes_of(""));
    instance.wait_until_idle();

    CHECK(seen_by_self == std::vector<std::size_t>{0});
    REQUIRE(seen_after.size() == 3);
    CHECK(seen_after[0].reason == "first");
    CHECK(seen_after[1].reason == "second");
    CHECK(seen_after[2].reason == "thrown");
    CHECK(seen_after[0].module == "checker");
    CHECK(seen_after[0].stage == Stage::Prepare);
    CHECK(seen_after[0].path == "/check");
    CHECK(diagnostics == 3);
}

TEST_CASE("a module can unregister one of its observers", "[c-boundary][observer]") {
    phalanx::Instance instance{{.workers = 1}};
    auto chat = instance.add_module("chat");
    auto other = instance.add_module("other");

    std::vector<std::string> calls;
    const auto kept = chat.observe(Stage::Handle, "/chat",
                                   [&](const phalanx::Command&) { calls.emplace_back("kept"); });
    const auto dropped = chat.observe(
        Stage::Handle, "/chat", [&](const phalanx::Command&) { calls.emplace_back("dropped"); });
    instance.wait_until_idle();

    CHECK_FALSE(other.unobserve(dropped));
    CHECK(chat.unobserve(dropped));
    CHECK_FALSE(chat.unobserve(dropped));
    chat.submit("/chat", bytes_of(""));
    instance.wait_until_idle();

    CHECK(calls == std::vector<std::string>{"kept"});
    CHECK(kept != dropped);
}

TEST_CASE("an observer unregistered mid-stage is marked unavailable", "[c-boundary][observer]") {
    phalanx::Instance instance{{.workers = 1}};
    auto chat = instance.add_module("chat");

    std::optional<phalanx::ObserverId> later;
    std::vector<phalanx::FailureMark> marks;
    chat.observe(Stage::Handle, "/chat", [&](const phalanx::Command&) { chat.unobserve(*later); });
    later = chat.observe(Stage::Handle, "/chat", [](const phalanx::Command&) {});
    chat.observe(Stage::Conclude, "/chat", [&](const phalanx::Command& command) {
        marks.assign(command.context.failures().begin(), command.context.failures().end());
    });
    instance.wait_until_idle();

    chat.submit("/chat", bytes_of(""));
    instance.wait_until_idle();

    REQUIRE(marks.size() == 1);
    CHECK(marks[0].reason == "observer unavailable");
}

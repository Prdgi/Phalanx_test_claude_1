#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "phalanx/diagnostics.hpp"
#include "phalanx/instance.hpp"

namespace {

using phalanx::Module;
using phalanx::ModuleState;
using phalanx::RefusalReason;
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

ModuleState bytes_of(std::string_view text) {
    const auto* first = reinterpret_cast<const std::byte*>(text.data());
    return {first, first + text.size()};
}

std::string text_of(std::span<const std::byte> bytes) {
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

} // namespace

TEST_CASE("starting a second module with the same name is refused", "[modules]") {
    phalanx::Instance instance;
    (void)instance.start_module({.name = "clock", .version = "1"});

    CHECK_THROWS_AS(instance.start_module({.name = "clock", .version = "2"}),
                    std::invalid_argument);
    CHECK_THROWS_AS(instance.add_module("clock"), std::invalid_argument);
}

TEST_CASE("a stopped module's name is free again", "[modules]") {
    phalanx::Instance instance;
    (void)instance.start_module({.name = "clock"});
    (void)instance.stop_module("clock");

    CHECK_NOTHROW(instance.start_module({.name = "clock"}));
}

TEST_CASE("the start hook gets the module's handle, which carries its name and version",
          "[modules]") {
    phalanx::Instance instance;
    Log log;

    const Module clock = instance.start_module(
        {.name = "clock", .version = "1.2", .start = [&](Module& module) {
             log.add(std::string{module.name()} + " " + std::string{module.version()});
             module.observe(Stage::Handle, "/tick",
                            [&](const phalanx::Command&) { log.add("tick"); });
         }});
    auto client = instance.add_module("client");
    (void)client.submit("/tick", no_payload());
    instance.wait_until_idle();

    CHECK(clock.version() == "1.2");
    CHECK(log.entries() == std::vector<std::string>{"clock 1.2", "tick"});
}

TEST_CASE("a start hook that throws leaves no module behind", "[modules]") {
    phalanx::Instance instance;
    int starts_reported = 0;
    auto audit = instance.add_module("audit");
    instance.wait_until_idle();
    audit.observe(Stage::Handle, std::string{phalanx::module_start_diagnostic_path},
                  [&](const phalanx::Command&) { ++starts_reported; });

    CHECK_THROWS_AS(instance.start_module({.name = "broken",
                                           .start =
                                               [](Module& module) {
                                                   module.observe(Stage::Handle, "/",
                                                                  [](const phalanx::Command&) {});
                                                   throw std::runtime_error{"no"};
                                               }}),
                    std::runtime_error);
    instance.wait_until_idle();

    CHECK(starts_reported == 0);
    CHECK_NOTHROW(instance.start_module({.name = "broken"}));
}

TEST_CASE("stop drains the module's running commands before calling its stop hook",
          "[modules][drain]") {
    phalanx::Instance instance{{.workers = 2}};
    Log log;
    Signal started;
    Signal release;

    (void)instance.start_module({.name = "slow",
                                 .start =
                                     [&](Module& module) {
                                         module.observe(Stage::Handle, "/work",
                                                        [&](const phalanx::Command&) {
                                                            started.raise();
                                                            (void)release.wait();
                                                            log.add("work finished");
                                                        });
                                     },
                                 .stop =
                                     [&](Module&) {
                                         log.add("stop hook");
                                         return ModuleState{};
                                     }});
    auto client = instance.add_module("client");
    (void)client.submit("/work", no_payload());
    REQUIRE(started.wait());

    std::atomic<bool> stopped = false;
    std::thread stopper{[&] {
        (void)instance.stop_module("slow");
        stopped = true;
    }};
    std::this_thread::sleep_for(50ms);
    CHECK_FALSE(stopped);

    release.raise();
    stopper.join();
    CHECK(stopped);
    CHECK(log.entries() == std::vector<std::string>{"work finished", "stop hook"});
}

TEST_CASE("a stopped module's observers no longer run and its handles are retired", "[modules]") {
    phalanx::Instance instance;
    int ticks = 0;
    auto clock = instance.add_module("clock");
    clock.observe(Stage::Handle, "/tick", [&](const phalanx::Command&) { ++ticks; });
    auto client = instance.add_module("client");

    (void)instance.stop_module("clock");
    (void)client.submit("/tick", no_payload());
    instance.wait_until_idle();

    CHECK(ticks == 0);
    const auto refused = clock.submit("/tick", no_payload());
    CHECK_FALSE(refused.accepted());
    CHECK(refused.reason == RefusalReason::ModuleStopped);
    CHECK_THROWS_AS(clock.observe(Stage::Handle, "/tick", [](const phalanx::Command&) {}),
                    std::logic_error);
}

TEST_CASE("the stop hook can still submit, and its saved state is returned", "[modules]") {
    phalanx::Instance instance;
    Log log;
    auto audit = instance.add_module("audit");
    audit.observe(Stage::Handle, "/saved", [&](const phalanx::Command&) { log.add("saved"); });

    (void)instance.start_module({.name = "store", .stop = [](Module& module) {
                                     CHECK(module.submit("/saved", no_payload()).accepted());
                                     return bytes_of("42 items");
                                 }});
    const ModuleState state = instance.stop_module("store");
    instance.wait_until_idle();

    CHECK(text_of(state) == "42 items");
    CHECK(log.entries() == std::vector<std::string>{"saved"});
}

TEST_CASE("stopping an unknown module is refused", "[modules]") {
    phalanx::Instance instance;

    CHECK_THROWS_AS(instance.stop_module("ghost"), std::invalid_argument);
    CHECK_THROWS_AS(instance.reload_module({.name = "ghost"}), std::invalid_argument);
}

TEST_CASE("reload swaps in the new version and hands it the saved state", "[modules][reload]") {
    phalanx::Instance instance;
    Log log;
    std::string restored;

    auto old_handle = instance.start_module(
        {.name = "store",
         .version = "1",
         .start =
             [&](Module& module) {
                 module.observe(Stage::Handle, "/ask",
                                [&](const phalanx::Command&) { log.add("v1"); });
             },
         .stop = [](Module&) { return bytes_of("state from v1"); }});
    auto client = instance.add_module("client");
    (void)client.submit("/ask", no_payload());
    instance.wait_until_idle();

    const Module new_handle = instance.reload_module(
        {.name = "store",
         .version = "2",
         .start = [&](Module&) { log.add("start instead of reload"); },
         .reload =
             [&](Module& module, std::span<const std::byte> state) {
                 restored = text_of(state);
                 module.observe(Stage::Handle, "/ask",
                                [&](const phalanx::Command&) { log.add("v2"); });
             }});
    (void)client.submit("/ask", no_payload());
    instance.wait_until_idle();

    CHECK(restored == "state from v1");
    CHECK(new_handle.version() == "2");
    CHECK(log.entries() == std::vector<std::string>{"v1", "v2"});
    CHECK(old_handle.submit("/ask", no_payload()).reason == RefusalReason::ModuleStopped);
}

TEST_CASE("a replacement without a reload hook is started afresh", "[modules][reload]") {
    phalanx::Instance instance;
    bool started = false;
    (void)instance.start_module(
        {.name = "store", .stop = [](Module&) { return bytes_of("dropped"); }});

    (void)instance.reload_module({.name = "store", .start = [&](Module&) { started = true; }});

    CHECK(started);
}

TEST_CASE("module start and stop emit diagnostics naming the module and version",
          "[modules][diagnostics]") {
    // One worker, so the stop and start of a reload are observed in the order emitted.
    phalanx::Instance instance{{.workers = 1}};
    std::mutex mutex;
    std::vector<std::string> seen;
    auto audit = instance.add_module("audit");
    instance.wait_until_idle();
    audit.observe(Stage::Handle, "/phalanx/module", [&](const phalanx::Command& command) {
        const auto diagnostic = phalanx::read_module_diagnostic(command);
        REQUIRE(diagnostic);
        const std::scoped_lock lock{mutex};
        seen.push_back(std::string{command.path} + " " + diagnostic->module + " " +
                       diagnostic->version + (diagnostic->reload ? " reload" : ""));
    });

    (void)instance.start_module({.name = "store", .version = "1"});
    instance.wait_until_idle();
    (void)instance.reload_module({.name = "store", .version = "2"});
    instance.wait_until_idle();
    (void)instance.stop_module("store");
    instance.wait_until_idle();

    CHECK(seen == std::vector<std::string>{
                      "/phalanx/module/start store 1",
                      "/phalanx/module/stop store 1 reload",
                      "/phalanx/module/start store 2 reload",
                      "/phalanx/module/stop store 2",
                  });
}

TEST_CASE("an observer of a module stopped mid-stage is marked unavailable", "[modules][drain]") {
    phalanx::Instance instance{{.workers = 1}};
    Signal started;
    Signal release;
    std::vector<phalanx::FailureMark> marks;

    auto first = instance.add_module("first");
    auto second = instance.add_module("second");
    auto audit = instance.add_module("audit");
    instance.wait_until_idle();
    first.observe(Stage::Handle, "/work", [&](const phalanx::Command&) {
        started.raise();
        (void)release.wait();
    });
    second.observe(Stage::Handle, "/work", [](const phalanx::Command&) {});
    audit.observe(Stage::Conclude, "/work", [&](const phalanx::Command& command) {
        const auto failures = command.context.failures();
        marks.assign(failures.begin(), failures.end());
    });

    (void)audit.submit("/work", no_payload());
    REQUIRE(started.wait());
    (void)instance.stop_module("second");
    release.raise();
    instance.wait_until_idle();

    REQUIRE(marks.size() == 1);
    CHECK(marks[0].module == "second");
    CHECK(marks[0].stage == Stage::Handle);
    CHECK(marks[0].reason == "observer unavailable");
}

TEST_CASE("a module cannot stop itself from its own observer", "[modules]") {
    phalanx::Instance instance;
    std::vector<std::string> reasons;
    auto loop = instance.add_module("loop");
    loop.observe(Stage::Handle, "/quit",
                 [&](const phalanx::Command&) { (void)instance.stop_module("loop"); });
    loop.observe(Stage::Conclude, "/quit", [&](const phalanx::Command& command) {
        for (const auto& mark : command.context.failures()) {
            reasons.push_back(mark.reason);
        }
    });

    (void)loop.submit("/quit", no_payload());
    instance.wait_until_idle();

    CHECK(reasons ==
          std::vector<std::string>{"module 'loop' cannot be stopped from its own observer"});
}

TEST_CASE("another module can stop a module from inside an observer", "[modules]") {
    phalanx::Instance instance;
    auto manager = instance.add_module("manager");
    (void)instance.add_module("target");
    std::atomic<bool> stopped = false;
    manager.observe(Stage::Handle, "/stop-target", [&](const phalanx::Command&) {
        (void)instance.stop_module("target");
        stopped = true;
    });

    (void)manager.submit("/stop-target", no_payload());
    instance.wait_until_idle();

    CHECK(stopped);
    CHECK_NOTHROW(instance.start_module({.name = "target"}));
}

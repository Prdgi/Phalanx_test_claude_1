#include <catch2/catch_test_macros.hpp>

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

using phalanx::Priority;
using phalanx::RefusalReason;
using phalanx::Stage;
using phalanx::UnstartedCommand;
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

// A log written from workers and the stopping thread alike.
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

phalanx::Submission submit(phalanx::Module& module, std::string_view path,
                           Priority priority = Priority::Normal) {
    return module.submit(path, std::span<const std::byte>{}, priority);
}

// Waits until `module` sees its submissions refused because the instance is stopping. Each probe
// submitted before then is accepted, so it uses a path no observer watches.
bool wait_until_stopping(phalanx::Module& module) {
    const auto deadline = std::chrono::steady_clock::now() + patience;
    while (std::chrono::steady_clock::now() < deadline) {
        const auto submission = submit(module, "/probe", Priority::VeryLow);
        if (!submission.accepted() && submission.reason == RefusalReason::Stopping) {
            return true;
        }
        std::this_thread::sleep_for(1ms);
    }
    return false;
}

std::vector<std::string> paths_of(const std::vector<UnstartedCommand>& commands) {
    std::vector<std::string> paths;
    for (const auto& command : commands) {
        if (command.path != "/probe") {
            paths.push_back(command.path);
        }
    }
    return paths;
}

} // namespace

TEST_CASE("a full queue refuses new submissions as queue full", "[shutdown][queue-full]") {
    phalanx::Instance instance{{.workers = 1, .queue_capacity = 1}};
    auto client = instance.add_module("client");
    instance.wait_until_idle(); // Let the module start diagnostic pass.

    Signal started;
    Signal release;
    client.observe(Stage::Handle, "/block", [&](const phalanx::Command&) {
        started.raise();
        (void)release.wait();
    });

    REQUIRE(submit(client, "/block").accepted());
    REQUIRE(started.wait());
    // The running command does not count against the capacity; this one fills the queue.
    REQUIRE(submit(client, "/waits").accepted());

    const auto refused = submit(client, "/too-many");
    CHECK_FALSE(refused.accepted());
    CHECK(refused.reason == RefusalReason::QueueFull);

    release.raise();
    instance.wait_until_idle();
    CHECK(submit(client, "/room-again").accepted());
    instance.wait_until_idle();
}

TEST_CASE("a queue-full refusal emits no refusal diagnostic", "[shutdown][queue-full]") {
    phalanx::Instance instance{{.workers = 1, .queue_capacity = 1}};
    auto client = instance.add_module("client");
    instance.wait_until_idle(); // Let the module start diagnostic pass.

    Signal started;
    Signal release;
    int diagnostics = 0;
    client.observe(Stage::Handle, "/block", [&](const phalanx::Command&) {
        started.raise();
        (void)release.wait();
    });
    client.observe(Stage::Handle, std::string{phalanx::refusal_diagnostic_path},
                   [&](const phalanx::Command&) { ++diagnostics; });

    submit(client, "/block");
    REQUIRE(started.wait());
    submit(client, "/waits");
    REQUIRE(submit(client, "/too-many").reason == RefusalReason::QueueFull);
    // A reserved path on a full queue is refused as full, too, and so reports nothing.
    CHECK(submit(client, "/phalanx/forged").reason == RefusalReason::QueueFull);

    release.raise();
    instance.wait_until_idle();
    CHECK(diagnostics == 0);
}

TEST_CASE("a full queue still takes the framework's failure diagnostics",
          "[shutdown][queue-full]") {
    phalanx::Instance instance{{.workers = 1, .queue_capacity = 1}};
    auto client = instance.add_module("client");
    instance.wait_until_idle(); // Let the module start diagnostic pass.

    Signal started;
    Signal release;
    int failures_reported = 0;
    client.observe(Stage::Handle, "/block", [&](const phalanx::Command&) {
        started.raise();
        (void)release.wait();
        throw std::runtime_error{"broken"};
    });
    client.observe(Stage::Handle, std::string{phalanx::failure_diagnostic_path},
                   [&](const phalanx::Command&) { ++failures_reported; });

    submit(client, "/block");
    REQUIRE(started.wait());
    REQUIRE(submit(client, "/waits").accepted());

    release.raise();
    instance.wait_until_idle();
    CHECK(failures_reported == 1);
}

TEST_CASE("stopping finishes the running command, then hands over the waiting ones in queue order",
          "[shutdown][handover]") {
    phalanx::Instance instance{{.workers = 1}};
    auto client = instance.add_module("client", {.priority_ceiling = Priority::High});
    instance.wait_until_idle(); // Let the module start diagnostic pass.

    Log log;
    Signal started;
    Signal release;
    std::vector<UnstartedCommand> handed;
    instance.set_handover([&](std::vector<UnstartedCommand> commands) {
        log.add("handover");
        handed = std::move(commands);
    });
    client.observe(Stage::Handle, "/", [&](const phalanx::Command& command) {
        if (command.path == "/running") {
            started.raise();
            (void)release.wait();
        }
        log.add(std::string{command.path});
    });

    submit(client, "/running");
    REQUIRE(started.wait());
    const auto low = submit(client, "/low", Priority::Low);
    const auto high =
        client.submit("/high", std::span<const std::byte>{}, Priority::VeryHigh, "key");

    std::thread stopper{[&] { instance.stop(); }};
    REQUIRE(wait_until_stopping(client));
    release.raise();
    stopper.join();

    CHECK(log.entries() == std::vector<std::string>{"/running", "handover"});
    REQUIRE(paths_of(handed) == std::vector<std::string>{"/high", "/low"});
    const auto& first = handed[0];
    CHECK(first.id == high.id);
    CHECK(first.submitter == "client");
    CHECK(first.requested_priority == Priority::VeryHigh);
    CHECK(first.priority == Priority::High);
    CHECK(first.serial_key == "key");
    CHECK(handed[1].id == low.id);
}

TEST_CASE("without a handover, stopping runs every waiting command first", "[shutdown][drain]") {
    Log log;
    {
        phalanx::Instance instance{{.workers = 2}};
        auto client = instance.add_module("client");
        instance.wait_until_idle(); // Let the module start diagnostic pass.

        Signal started;
        Signal release;
        client.observe(Stage::Handle, "/", [&](const phalanx::Command& command) {
            if (command.path == "/running") {
                started.raise();
                (void)release.wait();
            }
            log.add(std::string{command.path});
        });

        // One key, so the two workers cannot start the waiting commands early.
        client.submit("/running", std::span<const std::byte>{}, Priority::Normal, "key");
        REQUIRE(started.wait());
        client.submit("/first", std::span<const std::byte>{}, Priority::Normal, "key");
        client.submit("/second", std::span<const std::byte>{}, Priority::Normal, "key");

        std::thread stopper{[&] { instance.stop(); }};
        REQUIRE(wait_until_stopping(client));
        release.raise();
        stopper.join();
    }
    auto entries = log.entries();
    std::erase(entries, "/probe");
    CHECK(entries == std::vector<std::string>{"/running", "/first", "/second"});
}

TEST_CASE("destroying an instance without a handover runs its waiting commands",
          "[shutdown][drain]") {
    int finished = 0;
    {
        phalanx::Instance instance{{.workers = 1}};
        auto client = instance.add_module("client");
        client.observe(Stage::Handle, "/job", [&](const phalanx::Command&) { ++finished; });
        for (int i = 0; i < 5; ++i) {
            submit(client, "/job");
        }
    }
    CHECK(finished == 5);
}

TEST_CASE("an observer submitting while the instance stops is refused as stopping", "[shutdown]") {
    phalanx::Instance instance{{.workers = 1}};
    auto client = instance.add_module("client");

    Signal started;
    Signal release;
    phalanx::Submission from_observer;
    client.observe(Stage::Handle, "/running", [&](const phalanx::Command&) {
        started.raise();
        (void)release.wait();
        from_observer = submit(client, "/follow");
    });

    submit(client, "/running");
    REQUIRE(started.wait());
    std::thread stopper{[&] { instance.stop(); }};
    REQUIRE(wait_until_stopping(client));
    release.raise();
    stopper.join();

    CHECK_FALSE(from_observer.accepted());
    CHECK(from_observer.reason == RefusalReason::Stopping);
}

TEST_CASE("a failure diagnostic raised while stopping is handed over, not lost",
          "[shutdown][handover]") {
    phalanx::Instance instance{{.workers = 1}};
    auto client = instance.add_module("client");

    Signal started;
    Signal release;
    std::vector<UnstartedCommand> handed;
    instance.set_handover(
        [&](std::vector<UnstartedCommand> commands) { handed = std::move(commands); });
    client.observe(Stage::Handle, "/running", [&](const phalanx::Command&) {
        started.raise();
        (void)release.wait();
        throw std::runtime_error{"broken"};
    });

    submit(client, "/running");
    REQUIRE(started.wait());
    std::thread stopper{[&] { instance.stop(); }};
    REQUIRE(wait_until_stopping(client));
    release.raise();
    stopper.join();

    CHECK(paths_of(handed) ==
          std::vector<std::string>{std::string{phalanx::failure_diagnostic_path}});
}

TEST_CASE("stopping twice hands over once, and an idle stopped instance is idle",
          "[shutdown][handover]") {
    phalanx::Instance instance{{.workers = 1}};
    auto client = instance.add_module("client");

    int handovers = 0;
    instance.set_handover([&](std::vector<UnstartedCommand>) { ++handovers; });

    Signal started;
    Signal release;
    client.observe(Stage::Handle, "/running", [&](const phalanx::Command&) {
        started.raise();
        (void)release.wait();
    });
    submit(client, "/running");
    REQUIRE(started.wait());
    submit(client, "/waits");

    std::thread stopper{[&] { instance.stop(); }};
    REQUIRE(wait_until_stopping(client));
    release.raise();
    stopper.join();
    instance.stop();
    instance.wait_until_idle();

    CHECK(handovers == 1);
    CHECK(submit(client, "/late").reason == RefusalReason::Stopping);
}

TEST_CASE("stopping with nothing waiting does not call the handover", "[shutdown][handover]") {
    phalanx::Instance instance{{.workers = 1}};
    int handovers = 0;
    instance.set_handover([&](std::vector<UnstartedCommand>) { ++handovers; });
    instance.stop();
    CHECK(handovers == 0);
}

TEST_CASE("stopping calls each module's instance-stopping hook, newest first, before refusing",
          "[shutdown][instance-stopping]") {
    Log log;
    phalanx::Instance instance{{.workers = 1}};
    for (const std::string name : {"older", "newer"}) {
        instance.start_module(
            {.name = name, .instance_stopping = [&log, name](phalanx::Module& self) {
                 const bool accepted = submit(self, "/probe").accepted();
                 log.add(name + (accepted ? " accepted" : " refused"));
             }});
    }
    instance.add_module("silent");
    instance.wait_until_idle();

    instance.stop();
    instance.stop();

    CHECK(log.entries() == std::vector<std::string>{"newer accepted", "older accepted"});
}

TEST_CASE("a module stopped earlier gets no instance-stopping call",
          "[shutdown][instance-stopping]") {
    Log log;
    phalanx::Instance instance{{.workers = 1}};
    instance.start_module(
        {.name = "gone", .instance_stopping = [&log](phalanx::Module&) { log.add("gone"); }});
    instance.stop_module("gone");

    instance.stop();

    CHECK(log.entries().empty());
}

TEST_CASE("a throwing instance-stopping hook still lets the instance stop, then reaches the caller",
          "[shutdown][instance-stopping]") {
    Log log;
    phalanx::Instance instance{{.workers = 1}};
    instance.start_module(
        {.name = "calm", .instance_stopping = [&log](phalanx::Module&) { log.add("calm"); }});
    auto failing =
        instance.start_module({.name = "failing", .instance_stopping = [](phalanx::Module&) {
                                   throw std::runtime_error("hook failed");
                               }});

    CHECK_THROWS_AS(instance.stop(), std::runtime_error);

    CHECK(log.entries() == std::vector<std::string>{"calm"});
    const auto after = submit(failing, "/late");
    CHECK_FALSE(after.accepted());
    CHECK(after.reason == RefusalReason::Stopping);
}

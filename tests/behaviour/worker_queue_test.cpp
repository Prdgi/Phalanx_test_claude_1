#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <map>
#include <mutex>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "phalanx/instance.hpp"

namespace {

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

// Counts threads arriving, and lets each wait until a given number have arrived.
class Meeting {
public:
    [[nodiscard]] bool arrive_and_wait_for(int expected) {
        std::unique_lock lock{mutex_};
        ++arrived_;
        changed_.notify_all();
        return changed_.wait_for(lock, patience, [&] { return arrived_ >= expected; });
    }

private:
    std::mutex mutex_;
    std::condition_variable changed_;
    int arrived_ = 0;
};

phalanx::Submission submit(phalanx::Module& module, std::string_view path) {
    return module.submit(path, std::span<const std::byte>{});
}

} // namespace

TEST_CASE("submitting returns accepted without waiting for the command to be processed",
          "[queue]") {
    phalanx::Instance instance{{.workers = 1}};
    auto slow = instance.add_module("slow");

    Signal started;
    Signal release;
    bool released = false;
    slow.observe(Stage::Handle, "/slow", [&](const phalanx::Command&) {
        started.raise();
        released = release.wait();
    });

    const auto submission = submit(slow, "/slow");

    // The observer is still blocked, yet submit has already returned.
    CHECK(submission.accepted());
    CHECK(started.wait());
    release.raise();
    instance.wait_until_idle();
    CHECK(released);
}

TEST_CASE("each accepted command gets a unique id", "[queue][metadata]") {
    phalanx::Instance instance{{.workers = 2}};
    auto client = instance.add_module("client");

    const auto first = submit(client, "/a");
    const auto second = submit(client, "/b");
    instance.wait_until_idle();

    CHECK(first.accepted());
    CHECK(second.accepted());
    CHECK(first.id != second.id);
}

TEST_CASE("several workers process different commands at the same time", "[queue][workers]") {
    phalanx::Instance instance{{.workers = 2}};
    auto pair = instance.add_module("pair");

    // Each command waits until the other has started: only possible if both run at once.
    Meeting meeting;
    std::mutex results_mutex;
    std::vector<bool> met;
    pair.observe(Stage::Handle, "/pair", [&](const phalanx::Command&) {
        const bool both = meeting.arrive_and_wait_for(2);
        const std::scoped_lock lock{results_mutex};
        met.push_back(both);
    });

    submit(pair, "/pair");
    submit(pair, "/pair");
    instance.wait_until_idle();

    CHECK(met == std::vector<bool>{true, true});
}

TEST_CASE("one command's observers run one after another, never in parallel", "[queue][workers]") {
    phalanx::Instance instance{{.workers = 4}};
    auto busy = instance.add_module("busy");

    // Per command: how many of its observers are running now, the most seen at once, and the
    // order its observers ran in.
    struct Trace {
        int running = 0;
        int most_at_once = 0;
        std::vector<std::string> order;
    };
    std::mutex traces_mutex;
    std::map<phalanx::CommandId, Trace> traces;

    auto record = [&](std::string label) {
        return [&, label = std::move(label)](const phalanx::Command& command) {
            {
                const std::scoped_lock lock{traces_mutex};
                auto& trace = traces[command.metadata.id];
                ++trace.running;
                trace.most_at_once = std::max(trace.most_at_once, trace.running);
                trace.order.push_back(label);
            }
            // Give another worker time to start this command's next observer, were it able to.
            std::this_thread::sleep_for(1ms);
            const std::scoped_lock lock{traces_mutex};
            --traces[command.metadata.id].running;
        };
    };
    busy.observe(Stage::Gate, "/job", record("gate"));
    busy.observe(Stage::Handle, "/job", record("handle 1"));
    busy.observe(Stage::Handle, "/job", record("handle 2"));
    busy.observe(Stage::Conclude, "/job", record("conclude"));

    constexpr int commands = 20;
    for (int i = 0; i < commands; ++i) {
        REQUIRE(submit(busy, "/job").accepted());
    }
    instance.wait_until_idle();

    REQUIRE(traces.size() == commands);
    for (const auto& [id, trace] : traces) {
        CHECK(trace.most_at_once == 1);
        CHECK(trace.order == std::vector<std::string>{"gate", "handle 1", "handle 2", "conclude"});
    }
}

TEST_CASE("commands of equal priority are taken first-in-first-out", "[queue][priority]") {
    phalanx::Instance instance{{.workers = 1}};
    auto client = instance.add_module("client");

    // Hold the only worker on a first command so the rest pile up in the queue.
    Signal started;
    Signal release;
    bool released = false;
    client.observe(Stage::Handle, "/hold", [&](const phalanx::Command&) {
        started.raise();
        released = release.wait();
    });
    std::vector<phalanx::CommandId> taken;
    client.observe(Stage::Handle, "/job",
                   [&](const phalanx::Command& command) { taken.push_back(command.metadata.id); });

    submit(client, "/hold");
    REQUIRE(started.wait());
    std::vector<phalanx::CommandId> submitted;
    for (int i = 0; i < 10; ++i) {
        submitted.push_back(submit(client, "/job").id);
    }
    release.raise();
    instance.wait_until_idle();

    CHECK(released);
    CHECK(taken == submitted);
}

TEST_CASE("an observer can submit a command, which is queued rather than run inside it",
          "[queue]") {
    phalanx::Instance instance{{.workers = 1}};
    auto relay = instance.add_module("relay");

    std::vector<std::string> log;
    relay.observe(Stage::Handle, "/first", [&](const phalanx::Command&) {
        log.push_back("first starts");
        CHECK(submit(relay, "/second").accepted());
        log.push_back("first ends");
    });
    relay.observe(Stage::Handle, "/second",
                  [&](const phalanx::Command&) { log.push_back("second"); });

    submit(relay, "/first");
    instance.wait_until_idle();

    CHECK(log == std::vector<std::string>{"first starts", "first ends", "second"});
}

TEST_CASE("destroying an instance with waiting commands and no handover runs them all",
          "[queue][shutdown]") {
    Signal started;
    Signal release;
    int finished = 0;
    {
        phalanx::Instance instance{{.workers = 1}};
        auto client = instance.add_module("client");
        client.observe(Stage::Handle, "/job", [&](const phalanx::Command&) {
            started.raise();
            (void)release.wait();
            ++finished;
        });

        submit(client, "/job");
        REQUIRE(started.wait());
        submit(client, "/job");
        release.raise();
        // Destroying lets the running command finish, then runs the waiting one.
    }
    CHECK(finished == 2);
}

TEST_CASE("an observer that throws on a worker leaves a failure mark and the worker carries on",
          "[queue][failure]") {
    phalanx::Instance instance{{.workers = 1}};
    auto fragile = instance.add_module("fragile");

    std::vector<std::size_t> marks_seen;
    fragile.observe(Stage::Handle, "/job",
                    [](const phalanx::Command&) { throw std::runtime_error{"broken"}; });
    fragile.observe(Stage::Conclude, "/job", [&](const phalanx::Command& command) {
        marks_seen.push_back(command.context.failures().size());
    });

    submit(fragile, "/job");
    submit(fragile, "/job");
    instance.wait_until_idle();

    CHECK(marks_seen == std::vector<std::size_t>{1, 1});
}

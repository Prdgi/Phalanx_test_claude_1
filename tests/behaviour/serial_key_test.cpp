#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "phalanx/instance.hpp"

namespace {

using phalanx::Priority;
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

    [[nodiscard]] bool raised() {
        const std::scoped_lock lock{mutex_};
        return raised_;
    }

private:
    std::mutex mutex_;
    std::condition_variable changed_;
    bool raised_ = false;
};

phalanx::Submission submit(phalanx::Module& module, std::string_view path,
                           std::string_view serial_key, Priority priority = Priority::Normal) {
    return module.submit(path, std::span<const std::byte>{}, priority, serial_key);
}

// Two workers. `/hold` keeps one busy until released, so what the other worker can and cannot
// take while it waits is observable.
class TwoWorkers {
public:
    TwoWorkers()
        : client_(instance_.add_module("client", {.priority_ceiling = Priority::Immediate})) {
        client_.observe(Stage::Handle, "/hold", [this](const phalanx::Command&) {
            held_.raise();
            released_ = release_.wait();
        });
        client_.observe(Stage::Handle, "/run", [this](const phalanx::Command& command) {
            const std::scoped_lock lock{mutex_};
            ran_.push_back(command.metadata.id.value);
            ran_changed_.notify_all();
        });
    }

    phalanx::Module& client() { return client_; }

    /// Holds one worker on a command carrying `serial_key`, and waits until it is running.
    [[nodiscard]] bool hold(std::string_view serial_key) {
        submit(client_, "/hold", serial_key);
        return held_.wait();
    }

    /// Waits until `id` has run, or patience runs out.
    [[nodiscard]] bool wait_for_run(phalanx::CommandId id) {
        std::unique_lock lock{mutex_};
        return ran_changed_.wait_for(lock, patience, [&] { return has_run(id); });
    }

    [[nodiscard]] bool has_run(phalanx::CommandId id) const {
        for (const auto ran : ran_) {
            if (ran == id.value) {
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] bool has_run_now(phalanx::CommandId id) {
        const std::scoped_lock lock{mutex_};
        return has_run(id);
    }

    /// Releases the held worker, waits for every command, and returns the ids in run order.
    std::vector<std::uint64_t> drain() {
        release_.raise();
        instance_.wait_until_idle();
        CHECK(released_);
        return ran_;
    }

private:
    // Declared before the instance, so they outlive the workers that use them.
    Signal held_;
    Signal release_;
    bool released_ = false;
    std::mutex mutex_;
    std::condition_variable ran_changed_;
    std::vector<std::uint64_t> ran_;
    phalanx::Instance instance_{{.workers = 2}};
    phalanx::Module client_;
};

} // namespace

TEST_CASE("a command waits while another with the same serial key runs", "[serial-key]") {
    TwoWorkers workers;
    REQUIRE(workers.hold("account-7"));

    const auto same = submit(workers.client(), "/run", "account-7");
    const auto unkeyed = submit(workers.client(), "/run", "");

    // The free worker skips the blocked command and runs the one behind it.
    REQUIRE(workers.wait_for_run(unkeyed.id));
    CHECK_FALSE(workers.has_run_now(same.id));

    CHECK(workers.drain() == std::vector<std::uint64_t>{unkeyed.id.value, same.id.value});
}

TEST_CASE("commands with different serial keys run at the same time", "[serial-key]") {
    TwoWorkers workers;
    REQUIRE(workers.hold("account-7"));

    const auto other = submit(workers.client(), "/run", "account-8");

    CHECK(workers.wait_for_run(other.id));
    workers.drain();
}

TEST_CASE("a command without a serial key runs beside a keyed one", "[serial-key]") {
    TwoWorkers workers;
    REQUIRE(workers.hold("account-7"));

    const auto unkeyed = submit(workers.client(), "/run", "");

    CHECK(workers.wait_for_run(unkeyed.id));
    workers.drain();
}

TEST_CASE("commands sharing a serial key never overlap across many workers", "[serial-key]") {
    phalanx::Instance instance{{.workers = 4}};
    auto client = instance.add_module("client");
    instance.wait_until_idle(); // Let the module start diagnostic pass.

    std::atomic<int> running{0};
    std::atomic<int> most_at_once{0};
    std::atomic<int> runs{0};
    client.observe(Stage::Handle, "/", [&](const phalanx::Command&) {
        const int now = ++running;
        int most = most_at_once.load();
        while (now > most && !most_at_once.compare_exchange_weak(most, now)) {
        }
        std::this_thread::sleep_for(1ms);
        --running;
        ++runs;
    });

    constexpr int count = 40;
    for (int i = 0; i < count; ++i) {
        submit(client, "/run", "shared");
    }
    instance.wait_until_idle();

    CHECK(runs == count);
    CHECK(most_at_once == 1);
}

TEST_CASE("serial keys do not change priority order", "[serial-key][priority]") {
    // One worker, held by an unkeyed command, so the whole queue forms before anything runs.
    phalanx::Instance instance{{.workers = 1}};
    auto client = instance.add_module("client", {.priority_ceiling = Priority::Immediate});

    Signal held;
    Signal release;
    std::mutex mutex;
    std::vector<std::uint64_t> order;
    client.observe(Stage::Handle, "/hold", [&](const phalanx::Command&) {
        held.raise();
        CHECK(release.wait());
    });
    client.observe(Stage::Handle, "/run", [&](const phalanx::Command& command) {
        const std::scoped_lock lock{mutex};
        order.push_back(command.metadata.id.value);
    });

    submit(client, "/hold", "", Priority::Immediate);
    REQUIRE(held.wait());

    const auto low_keyed = submit(client, "/run", "a", Priority::Low);
    const auto normal = submit(client, "/run", "", Priority::Normal);
    const auto high_keyed = submit(client, "/run", "a", Priority::High);
    const auto normal_other_key = submit(client, "/run", "b", Priority::Normal);

    release.raise();
    instance.wait_until_idle();

    CHECK(order == std::vector<std::uint64_t>{high_keyed.id.value, normal.id.value,
                                              normal_other_key.id.value, low_keyed.id.value});
}

TEST_CASE("the serial key is visible in the command's metadata", "[serial-key][metadata]") {
    phalanx::Instance instance{{.workers = 1}};
    auto client = instance.add_module("client");
    instance.wait_until_idle(); // Let the module start diagnostic pass.

    std::mutex mutex;
    std::vector<std::string> seen;
    client.observe(Stage::Handle, "/", [&](const phalanx::Command& command) {
        const std::scoped_lock lock{mutex};
        seen.emplace_back(command.metadata.serial_key);
    });

    submit(client, "/keyed", "account-7");
    instance.wait_until_idle();
    client.submit("/plain", std::span<const std::byte>{});
    instance.wait_until_idle();

    CHECK(seen == std::vector<std::string>{"account-7", ""});
}

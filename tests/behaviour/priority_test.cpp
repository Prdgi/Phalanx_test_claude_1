#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <utility>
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

private:
    std::mutex mutex_;
    std::condition_variable changed_;
    bool raised_ = false;
};

phalanx::Submission submit(phalanx::Module& module, std::string_view path,
                           Priority priority = Priority::Normal) {
    return module.submit(path, std::span<const std::byte>{}, priority);
}

// One worker held busy on `/hold` while commands queue up behind it, so the order the queue
// hands them out can be observed once it is released.
class HeldQueue {
public:
    explicit HeldQueue(phalanx::Manifest manifest = {.priority_ceiling = Priority::Immediate})
        : client_(instance_.add_module("client", manifest)) {
        client_.observe(Stage::Handle, "/hold", [this](const phalanx::Command&) {
            held_.raise();
            released_ = release_.wait();
        });
        client_.observe(Stage::Handle, "/run", [this](const phalanx::Command& command) {
            const std::scoped_lock lock{mutex_};
            order_.push_back(command.metadata.id.value);
        });
        submit(client_, "/hold", Priority::Immediate);
        holding_ = held_.wait();
    }

    phalanx::Instance& instance() { return instance_; }
    phalanx::Module& client() { return client_; }

    /// Releases the worker, waits for every queued command, and returns the ids in run order.
    std::vector<std::uint64_t> drain() {
        release_.raise();
        instance_.wait_until_idle();
        CHECK(holding_);
        CHECK(released_);
        return order_;
    }

private:
    // Declared before the instance, so they outlive the worker that uses them.
    Signal held_;
    Signal release_;
    bool holding_ = false;
    bool released_ = false;
    std::mutex mutex_;
    std::vector<std::uint64_t> order_;
    phalanx::Instance instance_{{.workers = 1}};
    phalanx::Module client_;
};

} // namespace

TEST_CASE("higher-priority commands are taken before lower ones", "[priority]") {
    HeldQueue queue;
    const auto very_low = submit(queue.client(), "/run", Priority::VeryLow);
    const auto normal = submit(queue.client(), "/run", Priority::Normal);
    const auto immediate = submit(queue.client(), "/run", Priority::Immediate);
    const auto low = submit(queue.client(), "/run", Priority::Low);
    const auto very_high = submit(queue.client(), "/run", Priority::VeryHigh);
    const auto high = submit(queue.client(), "/run", Priority::High);

    CHECK(queue.drain() == std::vector<std::uint64_t>{immediate.id.value, very_high.id.value,
                                                      high.id.value, normal.id.value, low.id.value,
                                                      very_low.id.value});
}

TEST_CASE("commands of one priority are taken first-in-first-out", "[priority]") {
    HeldQueue queue;
    const auto first = submit(queue.client(), "/run", Priority::High);
    const auto lower = submit(queue.client(), "/run", Priority::Low);
    const auto second = submit(queue.client(), "/run", Priority::High);
    const auto third = submit(queue.client(), "/run", Priority::High);

    CHECK(queue.drain() == std::vector<std::uint64_t>{first.id.value, second.id.value,
                                                      third.id.value, lower.id.value});
}

TEST_CASE("a request above the module's ceiling is clamped to the ceiling", "[priority]") {
    HeldQueue queue;
    auto capped = queue.instance().add_module("capped", {.priority_ceiling = Priority::Low});

    // Requested Immediate but capped at Low, so a later Normal command overtakes it, and a
    // later Low command does not.
    const auto clamped = submit(capped, "/run", Priority::Immediate);
    const auto later_low = submit(queue.client(), "/run", Priority::Low);
    const auto later_normal = submit(queue.client(), "/run", Priority::Normal);

    CHECK(queue.drain() ==
          std::vector<std::uint64_t>{later_normal.id.value, clamped.id.value, later_low.id.value});
}

TEST_CASE("clamping is visible in the command's metadata", "[priority][metadata]") {
    phalanx::Instance instance{{.workers = 1}};
    auto capped = instance.add_module("capped", {.priority_ceiling = Priority::High});
    instance.wait_until_idle(); // Let the module start diagnostic pass.

    std::mutex mutex;
    std::vector<std::pair<Priority, Priority>> seen;
    capped.observe(Stage::Handle, "/", [&](const phalanx::Command& command) {
        const std::scoped_lock lock{mutex};
        seen.emplace_back(command.metadata.requested_priority, command.metadata.priority);
    });

    submit(capped, "/clamped", Priority::Immediate);
    instance.wait_until_idle();
    submit(capped, "/within", Priority::Low);
    instance.wait_until_idle();

    REQUIRE(seen.size() == 2);
    CHECK(seen[0].first == Priority::Immediate);
    CHECK(seen[0].second == Priority::High);
    CHECK(seen[1].first == Priority::Low);
    CHECK(seen[1].second == Priority::Low);
}

TEST_CASE("without a manifest a module is capped at Normal and requests Normal",
          "[priority][metadata]") {
    phalanx::Instance instance{{.workers = 1}};
    auto plain = instance.add_module("plain");
    instance.wait_until_idle(); // Let the module start diagnostic pass.

    std::mutex mutex;
    std::vector<std::pair<Priority, Priority>> seen;
    plain.observe(Stage::Handle, "/", [&](const phalanx::Command& command) {
        const std::scoped_lock lock{mutex};
        seen.emplace_back(command.metadata.requested_priority, command.metadata.priority);
    });

    plain.submit("/default", std::span<const std::byte>{});
    instance.wait_until_idle();
    submit(plain, "/asks-high", Priority::VeryHigh);
    instance.wait_until_idle();

    REQUIRE(seen.size() == 2);
    CHECK(seen[0] == std::pair{Priority::Normal, Priority::Normal});
    CHECK(seen[1] == std::pair{Priority::VeryHigh, Priority::Normal});
}

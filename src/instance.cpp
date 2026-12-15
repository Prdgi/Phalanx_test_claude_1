#include "phalanx/instance.hpp"

#include <algorithm>
#include <array>
#include <condition_variable>
#include <deque>
#include <exception>
#include <map>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <stdexcept>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

#include "diagnostics_payload.hpp"

namespace phalanx {

namespace {

struct Registration {
    Stage stage;
    std::string path;
    std::string module;
    Observer observer;
    ObserverOrder order;
};

/// A command the framework has accepted, holding its own copy of everything an observer sees.
struct QueuedCommand {
    std::string path;
    std::vector<std::byte> payload;
    std::string submitter;
    CommandId id;
    Priority requested_priority = Priority::Normal;
    Priority priority = Priority::Normal;
    std::string serial_key;
};

constexpr std::size_t priority_count = static_cast<std::size_t>(Priority::Immediate) + 1;

/// Waiting commands, one first-in-first-out line per priority.
class PriorityQueue {
public:
    [[nodiscard]] bool empty() const noexcept {
        return std::all_of(lines_.begin(), lines_.end(),
                           [](const auto& line) { return line.empty(); });
    }

    void push(QueuedCommand command) {
        lines_[static_cast<std::size_t>(command.priority)].push_back(std::move(command));
    }

    /// True if some waiting command has no serial key in `busy`.
    [[nodiscard]] bool has_runnable(const std::unordered_set<std::string>& busy) const {
        return std::any_of(lines_.begin(), lines_.end(), [&](const auto& line) {
            return std::any_of(line.begin(), line.end(), [&](const QueuedCommand& command) {
                return runnable(command, busy);
            });
        });
    }

    /// Removes and returns the oldest command of the highest priority whose serial key is not
    /// in `busy`. Skipped commands keep their place. There must be such a command.
    QueuedCommand take(const std::unordered_set<std::string>& busy) {
        for (auto line = lines_.rbegin(); line != lines_.rend(); ++line) {
            const auto found =
                std::find_if(line->begin(), line->end(),
                             [&](const QueuedCommand& command) { return runnable(command, busy); });
            if (found != line->end()) {
                QueuedCommand command = std::move(*found);
                line->erase(found);
                return command;
            }
        }
        throw std::logic_error("take with no runnable command in the priority queue");
    }

private:
    static bool runnable(const QueuedCommand& command,
                         const std::unordered_set<std::string>& busy) {
        return command.serial_key.empty() || !busy.contains(command.serial_key);
    }

    std::array<std::deque<QueuedCommand>, priority_count> lines_;
};

/// An observer resolved for one stage, with what a failure mark needs to name it.
struct ResolvedObserver {
    std::string module;
    std::string path;
    Observer observer;
};

constexpr std::array all_stages{Stage::Gate, Stage::Prepare, Stage::Handle, Stage::Conclude};

/// True if an observer on `observed` receives a command on `path`: the same path, or one in its
/// subtree, compared by whole literal segments.
bool in_subtree(std::string_view observed, std::string_view path) {
    if (observed == "/") {
        return true;
    }
    if (!path.starts_with(observed)) {
        return false;
    }
    return path.size() == observed.size() || path[observed.size()] == '/';
}

/// The number of segments in a path; the root `/` has none.
std::size_t depth_of(std::string_view path) {
    if (path == "/") {
        return 0;
    }
    return static_cast<std::size_t>(std::count(path.begin(), path.end(), '/'));
}

bool names(const std::vector<std::string>& modules, const std::string& module) {
    return std::find(modules.begin(), modules.end(), module) != modules.end();
}

/// Orders one tier (same stage, same path depth) by run-before and run-after. `tier` is in
/// registration order, which settles ties and breaks cycles.
std::vector<const Registration*> order_tier(const std::vector<const Registration*>& tier) {
    const std::size_t count = tier.size();
    std::vector<std::vector<std::size_t>> later(count);
    std::vector<std::size_t> waiting_on(count, 0);

    // An edge from i to j means i runs before j.
    for (std::size_t i = 0; i < count; ++i) {
        for (std::size_t j = 0; j < count; ++j) {
            if (i == j) {
                continue;
            }
            if (names(tier[i]->order.run_before, tier[j]->module) ||
                names(tier[j]->order.run_after, tier[i]->module)) {
                later[i].push_back(j);
                ++waiting_on[j];
            }
        }
    }

    std::vector<const Registration*> ordered;
    std::vector<bool> placed(count, false);
    while (ordered.size() < count) {
        // The earliest registered observer that waits on nothing; if a cycle leaves none, the
        // earliest registered observer not yet placed.
        std::size_t next = count;
        for (std::size_t i = 0; i < count; ++i) {
            if (!placed[i] && waiting_on[i] == 0) {
                next = i;
                break;
            }
        }
        if (next == count) {
            next = static_cast<std::size_t>(std::find(placed.begin(), placed.end(), false) -
                                            placed.begin());
        }
        placed[next] = true;
        ordered.push_back(tier[next]);
        for (const std::size_t j : later[next]) {
            if (waiting_on[j] > 0) {
                --waiting_on[j];
            }
        }
    }
    return ordered;
}

} // namespace

struct Instance::Impl {
    static constexpr std::string_view unknown_exception_reason =
        "observer threw an exception that is not a std::exception";

    explicit Impl(InstanceOptions options) {
        std::size_t count = options.workers;
        if (count == 0) {
            count = std::thread::hardware_concurrency();
        }
        count = std::max<std::size_t>(count, 1);
        workers.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            workers.emplace_back([this] { work(); });
        }
    }

    ~Impl() { stop(); }

    Impl(const Impl&) = delete;
    Impl& operator=(const Impl&) = delete;
    Impl(Impl&&) = delete;
    Impl& operator=(Impl&&) = delete;

    // Module names and observer registrations, read by workers and written by modules.
    mutable std::shared_mutex registry_mutex;
    std::unordered_set<std::string> module_names;
    std::vector<Registration> registrations;

    // The queue and the count of commands not yet finished (queued plus running).
    std::mutex queue_mutex;
    std::condition_variable queue_ready;
    std::condition_variable idle;
    PriorityQueue queue;
    // Serial keys of the commands workers are running now.
    std::unordered_set<std::string> busy_keys;
    std::size_t unfinished = 0;
    std::uint64_t last_id = 0;
    bool stopping = false;

    // Declared last so the workers start after, and are joined before, everything they use.
    std::vector<std::thread> workers;

    /// The observers for `path` in `stage`, in the order they run: shallower paths first, then
    /// run-before and run-after, then registration order. Copied, so an observer that
    /// registers while running cannot invalidate the list being walked.
    std::vector<ResolvedObserver> resolve(Stage stage, std::string_view path) const {
        const std::shared_lock lock{registry_mutex};
        std::map<std::size_t, std::vector<const Registration*>> tiers;
        for (const auto& registration : registrations) {
            if (registration.stage == stage && in_subtree(registration.path, path)) {
                tiers[depth_of(registration.path)].push_back(&registration);
            }
        }
        std::vector<ResolvedObserver> observers;
        for (const auto& tier : tiers) {
            for (const Registration* registration : order_tier(tier.second)) {
                observers.push_back(
                    {registration->module, registration->path, registration->observer});
            }
        }
        return observers;
    }

    Submission submit(std::string_view submitter, Priority ceiling, std::string_view path,
                      std::span<const std::byte> payload, Priority requested,
                      std::string_view serial_key) {
        const Priority priority = std::min(requested, ceiling);
        if (in_subtree(diagnostics_prefix, path)) {
            {
                const std::scoped_lock lock{queue_mutex};
                if (stopping) {
                    return refused(RefusalReason::Stopping);
                }
            }
            emit(refusal_diagnostic_path,
                 detail::refusal_payload(
                     {std::string{submitter}, std::string{path}, RefusalReason::ReservedPath}),
                 priority);
            return refused(RefusalReason::ReservedPath);
        }
        // Copy outside the lock; the framework owns the command's memory from here on.
        QueuedCommand command{std::string{path},
                              std::vector<std::byte>(payload.begin(), payload.end()),
                              std::string{submitter},
                              {},
                              requested,
                              priority,
                              std::string{serial_key}};
        if (const auto id = enqueue(std::move(command))) {
            return {SubmitOutcome::Accepted, *id};
        }
        return refused(RefusalReason::Stopping);
    }

    static Submission refused(RefusalReason reason) { return {SubmitOutcome::Refused, {}, reason}; }

    /// Queues a diagnostic the framework submits itself, bypassing the reserved-prefix check.
    /// Dropped if the instance is stopping.
    void emit(std::string_view path, std::vector<std::byte> payload, Priority priority) {
        enqueue({std::string{path},
                 std::move(payload),
                 std::string{framework_submitter},
                 {},
                 priority,
                 priority,
                 {}});
    }

    /// Stamps an id on `command` and queues it, or returns nothing if the instance is stopping.
    std::optional<CommandId> enqueue(QueuedCommand command) {
        CommandId id;
        {
            const std::scoped_lock lock{queue_mutex};
            if (stopping) {
                return std::nullopt;
            }
            // Stamped under the lock, so ids rise in queue order.
            id = CommandId{++last_id};
            command.id = id;
            queue.push(std::move(command));
            ++unfinished;
        }
        queue_ready.notify_one();
        return id;
    }

    /// A worker's loop: take the next command by priority and run it, until the instance stops.
    void work() {
        while (true) {
            QueuedCommand command;
            {
                std::unique_lock lock{queue_mutex};
                queue_ready.wait(lock,
                                 [this] { return stopping || queue.has_runnable(busy_keys); });
                if (stopping) {
                    return;
                }
                command = queue.take(busy_keys);
                if (!command.serial_key.empty()) {
                    busy_keys.insert(command.serial_key);
                }
            }
            process(command);
            bool freed_key = false;
            {
                const std::scoped_lock lock{queue_mutex};
                if (!command.serial_key.empty()) {
                    busy_keys.erase(command.serial_key);
                    freed_key = true;
                }
                --unfinished;
                if (unfinished == 0) {
                    idle.notify_all();
                }
            }
            // A command waiting on the freed key may now run on another worker.
            if (freed_key) {
                queue_ready.notify_one();
            }
        }
    }

    /// Runs one command's observers one after another, stage by stage.
    void process(const QueuedCommand& queued) {
        const Metadata metadata{queued.id, queued.submitter, queued.requested_priority,
                                queued.priority, queued.serial_key};
        std::vector<FailureMark> failures;
        // A failure on a diagnostic is marked but not reported again, so a failing diagnostic
        // observer cannot feed itself.
        const bool reports_failures = !in_subtree(diagnostics_prefix, queued.path);

        // Each stage resolves its observers when it starts.
        for (const Stage stage : all_stages) {
            for (const auto& resolved : resolve(stage, queued.path)) {
                const Command command{queued.path, queued.payload, metadata, failures};
                if (auto reason = run_observer(resolved.observer, command)) {
                    failures.push_back({resolved.module, stage, resolved.path, std::move(*reason)});
                    if (reports_failures) {
                        emit(failure_diagnostic_path,
                             detail::failure_payload({queued.id, queued.path, failures.back()}),
                             queued.priority);
                    }
                }
            }
        }
    }

    /// Refuses new commands, waits for every worker to finish the command it is running, and
    /// leaves the rest in the queue to be dropped. Safe to call more than once.
    void stop() {
        {
            const std::scoped_lock lock{queue_mutex};
            stopping = true;
        }
        queue_ready.notify_all();
        for (auto& worker : workers) {
            if (worker.joinable()) {
                worker.join();
            }
        }
    }

    void wait_until_idle() {
        std::unique_lock lock{queue_mutex};
        idle.wait(lock, [this] { return unfinished == 0; });
    }

    /// Runs one observer. Returns why it failed, or nothing if it succeeded. No exception
    /// escapes: observers cannot abort a command.
    static std::optional<std::string> run_observer(const Observer& observer,
                                                   const Command& command) {
        try {
            observer(command);
            return std::nullopt;
        } catch (const std::exception& error) {
            return std::string{error.what()};
        } catch (...) {
            return std::string{unknown_exception_reason};
        }
    }
};

Instance::Instance(InstanceOptions options) : impl_(std::make_unique<Impl>(options)) {}

// Stopped while impl_ is still whole, because a running observer may call back into it.
Instance::~Instance() {
    impl_->stop();
}

Module Instance::add_module(std::string name, Manifest manifest) {
    if (name == framework_submitter) {
        throw std::invalid_argument("the module name '" + name + "' is reserved for the framework");
    }
    const std::scoped_lock lock{impl_->registry_mutex};
    if (!impl_->module_names.insert(name).second) {
        throw std::invalid_argument("a module named '" + name +
                                    "' is already registered in this instance");
    }
    return Module{*this, std::move(name), manifest};
}

void Instance::wait_until_idle() {
    impl_->wait_until_idle();
}

Module::Module(Instance& instance, std::string name, Manifest manifest)
    : instance_(&instance), name_(std::move(name)), manifest_(manifest) {}

void Module::observe(Stage stage, std::string path, Observer observer, ObserverOrder order) {
    const std::scoped_lock lock{instance_->impl_->registry_mutex};
    instance_->impl_->registrations.push_back(
        {stage, std::move(path), name_, std::move(observer), std::move(order)});
}

Submission Module::submit(std::string_view path, std::span<const std::byte> payload,
                          Priority priority, std::string_view serial_key) {
    return instance_->impl_->submit(name_, manifest_.priority_ceiling, path, payload, priority,
                                    serial_key);
}

} // namespace phalanx

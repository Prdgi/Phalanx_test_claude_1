#include "phalanx/instance.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <exception>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <stdexcept>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

#include "context_access.hpp"
#include "diagnostics_payload.hpp"
#include "path.hpp"

namespace phalanx {

namespace detail {

/// One started module, shared by its handles, its registrations and the instance.
struct ModuleRecord {
    enum class Phase {
        Running,  ///< Its observers run and its handles submit.
        Stopping, ///< Its observers no longer run; its stop hook may still submit.
        Stopped,  ///< Retired: its handles do nothing.
    };

    ModuleRecord(std::string name_, std::string version_, Manifest manifest_)
        : name(std::move(name_)), version(std::move(version_)), manifest(manifest_) {}

    const std::string name;
    const std::string version;
    const Manifest manifest;
    std::function<ModuleState(Module&)> stop_hook;
    std::function<void(Module&)> instance_stopping_hook;
    /// Rises with each module started, so the instance can call hooks newest first.
    std::uint64_t sequence = 0;

    std::mutex mutex;
    std::condition_variable drained;
    Phase phase = Phase::Running;
    // Calls to its observers in progress on workers now.
    std::size_t in_flight = 0;
};

} // namespace detail

namespace {

using detail::ModuleRecord;

/// The module whose observer this thread is running, if any; used to refuse a stop or reload
/// that would wait on itself.
thread_local const ModuleRecord* running_module = nullptr;

constexpr std::string_view observer_unavailable_reason = "observer unavailable";

struct Registration {
    std::uint64_t id;
    Stage stage;
    std::string path;
    std::string module;
    Observer observer;
    ObserverOrder order;
    std::shared_ptr<ModuleRecord> record;
    /// Cleared when the observer is unregistered, so a stage that already resolved it skips it.
    std::shared_ptr<std::atomic<bool>> active;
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
    std::optional<CommandId> follows;
    std::size_t follow_on_depth = 0;
    /// A read-only copy of the original command's context, for a follow-on.
    std::shared_ptr<const Context> original_context;
};

constexpr std::size_t priority_count = static_cast<std::size_t>(Priority::Immediate) + 1;

/// Waiting commands, one first-in-first-out line per priority.
class PriorityQueue {
public:
    [[nodiscard]] bool empty() const noexcept {
        return std::all_of(lines_.begin(), lines_.end(),
                           [](const auto& line) { return line.empty(); });
    }

    [[nodiscard]] std::size_t size() const noexcept {
        std::size_t total = 0;
        for (const auto& line : lines_) {
            total += line.size();
        }
        return total;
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
    std::shared_ptr<ModuleRecord> record;
    std::shared_ptr<const std::atomic<bool>> active;
};

constexpr std::array all_stages{Stage::Gate, Stage::Prepare, Stage::Handle, Stage::Conclude};

using detail::in_subtree;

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

    explicit Impl(InstanceOptions options) : capacity(options.queue_capacity) {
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
    std::map<std::string, std::shared_ptr<ModuleRecord>, std::less<>> modules;
    std::vector<Registration> registrations;
    std::uint64_t last_observer_id = 0;
    std::uint64_t last_module_sequence = 0;

    // The queue and the count of commands not yet finished (queued plus running).
    std::mutex queue_mutex;
    std::condition_variable queue_ready;
    std::condition_variable idle;
    PriorityQueue queue;
    // Serial keys of the commands workers are running now.
    std::unordered_set<std::string> busy_keys;
    std::size_t unfinished = 0;
    std::uint64_t last_id = 0;
    // Waiting commands beyond which modules' submissions are refused; zero means no limit.
    const std::size_t capacity;
    Handover handover;
    // Set once stop begins: modules' submissions are refused from then on.
    bool stopping = false;
    // Whether the waiting commands go to the handover at stop, rather than being run.
    bool handing_over = false;

    // Serialises stop(), so concurrent or repeated calls stop the instance once.
    std::mutex stop_mutex;
    bool stopped = false;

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
                observers.push_back({registration->module, registration->path,
                                     registration->observer, registration->record,
                                     registration->active});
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
                if (const auto reason = refusal_reason()) {
                    return refused(*reason);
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
                              std::string{serial_key},
                              {},
                              0,
                              {}};
        CommandId id;
        {
            const std::scoped_lock lock{queue_mutex};
            if (const auto reason = refusal_reason()) {
                return refused(*reason);
            }
            id = push(std::move(command));
        }
        queue_ready.notify_one();
        return {SubmitOutcome::Accepted, id};
    }

    static Submission refused(RefusalReason reason) { return {SubmitOutcome::Refused, {}, reason}; }

    /// Why a module's submission would be refused now, or nothing if it would be accepted.
    /// Needs queue_mutex held.
    [[nodiscard]] std::optional<RefusalReason> refusal_reason() const {
        if (stopping) {
            return RefusalReason::Stopping;
        }
        if (capacity != 0 && queue.size() >= capacity) {
            return RefusalReason::QueueFull;
        }
        return std::nullopt;
    }

    /// Queues a diagnostic the framework submits itself. It bypasses the reserved-prefix check
    /// and the queue's capacity, and is queued even while the instance stops, so that it is
    /// run or handed over rather than lost.
    void emit(std::string_view path, std::vector<std::byte> payload, Priority priority) {
        {
            const std::scoped_lock lock{queue_mutex};
            push({std::string{path},
                  std::move(payload),
                  std::string{framework_submitter},
                  {},
                  priority,
                  priority,
                  {},
                  {},
                  0,
                  {}});
        }
        queue_ready.notify_one();
    }

    /// Stamps an id on `command` and queues it. Needs queue_mutex held, so ids rise in queue
    /// order.
    CommandId push(QueuedCommand command) {
        const CommandId id{++last_id};
        command.id = id;
        queue.push(std::move(command));
        ++unfinished;
        return id;
    }

    /// True once a worker should stop taking commands: the instance is stopping and the
    /// waiting commands go to the handover, or there are none left to run. Needs queue_mutex
    /// held.
    [[nodiscard]] bool workers_done() const { return stopping && (handing_over || queue.empty()); }

    /// A worker's loop: take the next command by priority and run it, until the instance stops.
    void work() {
        while (true) {
            QueuedCommand command;
            {
                std::unique_lock lock{queue_mutex};
                queue_ready.wait(
                    lock, [this] { return workers_done() || queue.has_runnable(busy_keys); });
                if (workers_done()) {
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
            // A command waiting on the freed key may now run on another worker. While draining,
            // a worker waiting for the queue to empty must see that it has.
            if (freed_key || draining()) {
                queue_ready.notify_all();
            }
        }
    }

    /// Runs one command's observers one after another, stage by stage, then queues the
    /// follow-ons they attached.
    void process(const QueuedCommand& queued) {
        const Metadata metadata{
            queued.id,         queued.submitter, queued.requested_priority, queued.priority,
            queued.serial_key, queued.follows,   queued.follow_on_depth};
        const std::shared_ptr<Context> context =
            detail::ContextAccess::create(queued.follow_on_depth, queued.original_context);
        // A failure on a diagnostic is marked but not reported again, so a failing diagnostic
        // observer cannot feed itself.
        const bool reports_failures = !in_subtree(diagnostics_prefix, queued.path);

        // Each stage resolves its observers when it starts: an observer registered mid-command
        // joins from the next stage, and one whose module stops before it runs is marked
        // unavailable. A stage runs only its own observers, so none already run is rerun.
        for (const Stage stage : all_stages) {
            for (const auto& resolved : resolve(stage, queued.path)) {
                detail::ContextAccess::set_writer(*context, resolved.module);
                const Command command{queued.path, queued.payload, metadata, *context};
                auto thrown = run_module_observer(resolved, command);
                // Marks the observer made come first, then the one for what it threw.
                auto reasons = detail::ContextAccess::take_marked(*context);
                if (thrown) {
                    reasons.push_back(std::move(*thrown));
                }
                for (auto& reason : reasons) {
                    FailureMark mark{resolved.module, stage, resolved.path, std::move(reason)};
                    if (reports_failures) {
                        emit(failure_diagnostic_path,
                             detail::failure_payload({queued.id, queued.path, mark}),
                             queued.priority);
                    }
                    detail::ContextAccess::add_failure(*context, std::move(mark));
                }
            }
        }
        queue_follow_ons(queued, context);
    }

    /// Queues the follow-ons attached to `original`, in attach order, once its stages have
    /// finished. Each shares one read-only copy of the original's context: nothing writes to
    /// it from here on. Like diagnostics, they bypass the queue's capacity and are queued even
    /// while the instance stops, because they finish the work of an accepted command.
    void queue_follow_ons(const QueuedCommand& original, const std::shared_ptr<Context>& context) {
        auto follow_ons = detail::ContextAccess::take_follow_ons(*context);
        if (follow_ons.empty()) {
            return;
        }
        const std::shared_ptr<const Context> frozen = context;
        {
            const std::scoped_lock lock{queue_mutex};
            for (auto& follow_on : follow_ons) {
                push({std::move(follow_on.path),
                      std::move(follow_on.payload),
                      std::move(follow_on.module),
                      {},
                      original.requested_priority,
                      original.priority,
                      original.serial_key,
                      original.id,
                      original.follow_on_depth + 1,
                      frozen});
            }
        }
        queue_ready.notify_all();
    }

    [[nodiscard]] bool draining() {
        const std::scoped_lock lock{queue_mutex};
        return stopping;
    }

    /// Announces the stop, refuses new commands, lets every worker finish, then hands over
    /// what is still waiting. See Instance::stop. `announce` calls the modules'
    /// instance_stopping hooks and returns the first exception one threw.
    void stop(const std::function<std::exception_ptr()>& announce = {}) {
        const std::scoped_lock stop_lock{stop_mutex};
        if (stopped) {
            return;
        }
        const std::exception_ptr hook_error = announce ? announce() : nullptr;
        {
            const std::scoped_lock lock{queue_mutex};
            stopping = true;
            handing_over = static_cast<bool>(handover);
        }
        queue_ready.notify_all();
        for (auto& worker : workers) {
            if (worker.joinable()) {
                worker.join();
            }
        }

        std::vector<UnstartedCommand> unstarted;
        Handover receiver;
        {
            const std::scoped_lock lock{queue_mutex};
            // No worker runs now, so no serial key is busy.
            while (!queue.empty()) {
                QueuedCommand command = queue.take({});
                unstarted.push_back({std::move(command.path), std::move(command.payload),
                                     command.id, std::move(command.submitter),
                                     command.requested_priority, command.priority,
                                     std::move(command.serial_key), command.follows,
                                     command.follow_on_depth, std::move(command.original_context)});
            }
            unfinished = 0;
            receiver = handover;
        }
        idle.notify_all();
        stopped = true;
        if (!unstarted.empty()) {
            receiver(std::move(unstarted));
        }
        if (hook_error) {
            std::rethrow_exception(hook_error);
        }
    }

    void wait_until_idle() {
        std::unique_lock lock{queue_mutex};
        idle.wait(lock, [this] { return unfinished == 0; });
    }

    /// Runs one observer if its module is still running, counting it as in flight so that
    /// stopping the module waits for it. Returns why it failed, or nothing if it succeeded.
    static std::optional<std::string> run_module_observer(const ResolvedObserver& resolved,
                                                          const Command& command) {
        ModuleRecord& record = *resolved.record;
        {
            const std::scoped_lock lock{record.mutex};
            if (record.phase != ModuleRecord::Phase::Running || !resolved.active->load()) {
                return std::string{observer_unavailable_reason};
            }
            ++record.in_flight;
        }
        const ModuleRecord* const outer = running_module;
        running_module = &record;
        auto reason = run_observer(resolved.observer, command);
        running_module = outer;
        {
            const std::scoped_lock lock{record.mutex};
            --record.in_flight;
        }
        record.drained.notify_all();
        return reason;
    }

    /// Registers a module's name and returns its record. Throws std::invalid_argument if the
    /// name is reserved or taken.
    std::shared_ptr<ModuleRecord> register_module(const ModuleDefinition& definition) {
        if (definition.name == framework_submitter) {
            throw std::invalid_argument("the module name '" + definition.name +
                                        "' is reserved for the framework");
        }
        auto record = std::make_shared<ModuleRecord>(definition.name, definition.version,
                                                     definition.manifest);
        record->stop_hook = definition.stop;
        record->instance_stopping_hook = definition.instance_stopping;
        const std::scoped_lock lock{registry_mutex};
        record->sequence = ++last_module_sequence;
        if (!modules.try_emplace(definition.name, record).second) {
            throw std::invalid_argument("a module named '" + definition.name +
                                        "' is already registered in this instance");
        }
        return record;
    }

    /// Begins stopping the running module `name`: no observer of it runs from here on, and
    /// its registrations are removed. Returns its record.
    std::shared_ptr<ModuleRecord> begin_stop(std::string_view name) {
        const std::scoped_lock lock{registry_mutex};
        const auto found = modules.find(name);
        if (found == modules.end()) {
            throw std::invalid_argument("no module named '" + std::string{name} +
                                        "' is running in this instance");
        }
        std::shared_ptr<ModuleRecord> record = found->second;
        if (running_module == record.get()) {
            throw std::logic_error("module '" + std::string{name} +
                                   "' cannot be stopped from its own observer");
        }
        {
            const std::scoped_lock record_lock{record->mutex};
            if (record->phase != ModuleRecord::Phase::Running) {
                throw std::invalid_argument("module '" + std::string{name} +
                                            "' is already stopping");
            }
            record->phase = ModuleRecord::Phase::Stopping;
        }
        std::erase_if(registrations, [&](const Registration& registration) {
            return registration.record == record;
        });
        return record;
    }

    /// Waits until none of the stopping module's observers is running.
    static void drain(ModuleRecord& record) {
        std::unique_lock lock{record.mutex};
        record.drained.wait(lock, [&] { return record.in_flight == 0; });
    }

    /// Retires the module's handles, frees its name and reports that it stopped.
    void finish_stop(const std::shared_ptr<ModuleRecord>& record, bool reload) {
        {
            const std::scoped_lock lock{record->mutex};
            record->phase = ModuleRecord::Phase::Stopped;
        }
        {
            const std::scoped_lock lock{registry_mutex};
            modules.erase(record->name);
        }
        emit(module_stop_diagnostic_path,
             detail::module_payload({record->name, record->version, reload}), Priority::Normal);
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
    try {
        impl_->stop([this] { return announce_stopping(); });
    } catch (...) {
        // A destructor must not throw; the handover's failure has nowhere to go.
    }
}

void Instance::set_handover(Handover handover) {
    const std::scoped_lock lock{impl_->queue_mutex};
    impl_->handover = std::move(handover);
}

void Instance::stop() {
    impl_->stop([this] { return announce_stopping(); });
}

std::exception_ptr Instance::announce_stopping() {
    std::vector<std::shared_ptr<detail::ModuleRecord>> announced;
    {
        const std::shared_lock lock{impl_->registry_mutex};
        for (const auto& entry : impl_->modules) {
            if (entry.second->instance_stopping_hook) {
                announced.push_back(entry.second);
            }
        }
    }
    std::sort(announced.begin(), announced.end(),
              [](const auto& left, const auto& right) { return left->sequence > right->sequence; });
    std::exception_ptr first_error;
    for (const auto& record : announced) {
        {
            const std::scoped_lock lock{record->mutex};
            if (record->phase != detail::ModuleRecord::Phase::Running) {
                continue;
            }
        }
        try {
            Module module{*this, record};
            record->instance_stopping_hook(module);
        } catch (...) {
            if (!first_error) {
                first_error = std::current_exception();
            }
        }
    }
    return first_error;
}

Module Instance::add_module(std::string name, Manifest manifest) {
    return start_module({.name = std::move(name), .manifest = manifest});
}

Module Instance::start_module(ModuleDefinition definition) {
    return start(definition, nullptr);
}

ModuleState Instance::stop_module(std::string_view name) {
    return stop(name, false);
}

Module Instance::reload_module(ModuleDefinition replacement) {
    const ModuleState state = stop(replacement.name, true);
    return start(replacement, &state);
}

Module Instance::start(const ModuleDefinition& definition, const ModuleState* saved) {
    Module module{*this, impl_->register_module(definition)};
    try {
        for (const ObserverDeclaration& declaration : definition.observers) {
            module.observe(declaration);
        }
        if (saved != nullptr && definition.reload) {
            definition.reload(module, *saved);
        } else if (definition.start) {
            definition.start(module);
        }
    } catch (...) {
        // Undo the start without the stop hook: the module never finished starting.
        const auto record = impl_->begin_stop(definition.name);
        Impl::drain(*record);
        impl_->finish_stop(record, saved != nullptr);
        throw;
    }
    impl_->emit(module_start_diagnostic_path,
                detail::module_payload({definition.name, definition.version, saved != nullptr}),
                Priority::Normal);
    return module;
}

ModuleState Instance::stop(std::string_view name, bool reload) {
    const auto record = impl_->begin_stop(name);
    Impl::drain(*record);
    ModuleState state;
    try {
        if (record->stop_hook) {
            Module module{*this, record};
            state = record->stop_hook(module);
        }
    } catch (...) {
        impl_->finish_stop(record, reload);
        throw;
    }
    impl_->finish_stop(record, reload);
    return state;
}

void Instance::wait_until_idle() {
    impl_->wait_until_idle();
}

Module::Module(Instance& instance, std::shared_ptr<detail::ModuleRecord> record)
    : instance_(&instance), record_(std::move(record)) {}

std::string_view Module::name() const noexcept {
    return record_->name;
}

std::string_view Module::version() const noexcept {
    return record_->version;
}

ObserverId Module::observe(Stage stage, std::string path, Observer observer, ObserverOrder order) {
    auto& impl = *instance_->impl_;
    const std::scoped_lock lock{impl.registry_mutex};
    {
        const std::scoped_lock record_lock{record_->mutex};
        if (record_->phase != detail::ModuleRecord::Phase::Running) {
            throw std::logic_error("module '" + record_->name +
                                   "' is stopping and cannot register observers");
        }
    }
    const ObserverId id{++impl.last_observer_id};
    impl.registrations.push_back({id.value, stage, std::move(path), record_->name,
                                  std::move(observer), std::move(order), record_,
                                  std::make_shared<std::atomic<bool>>(true)});
    return id;
}

ObserverId Module::observe(ObserverDeclaration declaration) {
    return observe(declaration.stage, std::move(declaration.path), std::move(declaration.observer),
                   std::move(declaration.order));
}

bool Module::unobserve(ObserverId id) {
    auto& impl = *instance_->impl_;
    const std::scoped_lock lock{impl.registry_mutex};
    const auto found =
        std::find_if(impl.registrations.begin(), impl.registrations.end(),
                     [&](const Registration& registration) {
                         return registration.id == id.value && registration.record == record_;
                     });
    if (found == impl.registrations.end()) {
        return false;
    }
    found->active->store(false);
    impl.registrations.erase(found);
    return true;
}

Submission Module::submit(std::string_view path, std::span<const std::byte> payload,
                          Priority priority, std::string_view serial_key) {
    {
        const std::scoped_lock lock{record_->mutex};
        if (record_->phase == detail::ModuleRecord::Phase::Stopped) {
            return {SubmitOutcome::Refused, {}, RefusalReason::ModuleStopped};
        }
    }
    return instance_->impl_->submit(record_->name, record_->manifest.priority_ceiling, path,
                                    payload, priority, serial_key);
}

} // namespace phalanx

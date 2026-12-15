#pragma once

#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "phalanx/command.hpp"
#include "phalanx/diagnostics.hpp"

namespace phalanx {

class Instance;

/// Whether the framework took a submitted command.
enum class SubmitOutcome {
    Accepted, ///< Queued for a worker; it will be processed.
    Refused,  ///< Not queued; it will never be processed.
};

/// What submitting a command returns, immediately.
struct Submission {
    SubmitOutcome outcome = SubmitOutcome::Refused;
    /// The unique id stamped on the command. Meaningful only if the command was accepted.
    CommandId id{};
    /// Why the command was refused. Meaningful only if it was refused.
    RefusalReason reason = RefusalReason::Stopping;

    [[nodiscard]] bool accepted() const noexcept { return outcome == SubmitOutcome::Accepted; }
};

/// How an instance is set up when it is created.
struct InstanceOptions {
    /// The number of worker threads that take commands from the queue; at least one is used.
    /// Zero, the default, means one per hardware thread.
    std::size_t workers = 0;
    /// The most commands that may wait in the queue; a module's submission beyond it is
    /// refused as QueueFull. Commands being run do not count. Zero, the default, means no
    /// limit. The framework's own diagnostics are never refused, so they may exceed it.
    std::size_t queue_capacity = 0;
};

/// A command that was accepted but never started, handed over when its instance stopped.
///
/// It owns copies of everything its observers would have seen, so the receiver can persist it
/// or drop it after the instance is gone.
struct UnstartedCommand {
    std::string path;
    std::vector<std::byte> payload;
    CommandId id;
    std::string submitter;
    Priority requested_priority = Priority::Normal;
    Priority priority = Priority::Normal;
    std::string serial_key;
    /// The id of the original command, if this is a follow-on.
    std::optional<CommandId> follows;
    std::size_t follow_on_depth = 0;
    /// A read-only copy of the original command's context, if this is a follow-on.
    std::shared_ptr<const Context> original_context;
};

/// Receives the commands still waiting when an instance stops, in the order workers would have
/// taken them: highest priority first, first-in-first-out within a priority.
using Handover = std::function<void(std::vector<UnstartedCommand>)>;

/// What a module is permitted to do in its instance, set by whoever spawns the instance.
///
/// For now only the highest priority the module may request.
struct Manifest {
    /// Requests above this are queued at this priority instead.
    Priority priority_ceiling = Priority::Normal;
};

class Module;

/// Names one registered observer, so its module can unregister it. Unique within an instance.
struct ObserverId {
    std::uint64_t value = 0;

    friend auto operator<=>(const ObserverId&, const ObserverId&) = default;
};

/// An observer declared as plain data: the stage it runs in, the path whose subtree it
/// receives, its optional ordering against other modules, and the handler itself.
///
/// Compiled-in modules list their declarations in code; modules loaded later will read the
/// same fields from their manifest. Registering a declaration is the same as calling
/// Module::observe with its fields.
struct ObserverDeclaration {
    Stage stage = Stage::Handle;
    std::string path{};
    Observer observer{};
    ObserverOrder order{};
};

/// What a module saves when it stops, handed back to its replacement on reload. The framework
/// never interprets it.
using ModuleState = std::vector<std::byte>;

/// Everything the framework needs to start a module: who it is, what it may do, and its
/// lifecycle hooks. Every hook is optional.
///
/// Hooks are called on the thread that starts, stops or reloads the module, never by a worker.
/// There is no start-order guarantee between modules.
struct ModuleDefinition {
    /// Unique within the instance.
    std::string name;
    /// Free text the framework reports in module diagnostics but never compares.
    std::string version{};
    Manifest manifest{};
    /// Observers registered when the module starts or reloads, in this order, before its
    /// start or reload hook runs.
    std::vector<ObserverDeclaration> observers{};
    /// Called when the module starts. It may register further observers. If it throws, the
    /// module is stopped again, without its stop hook, and the exception reaches the caller.
    std::function<void(Module&)> start{};
    /// Called when the module stops, after its observers are unregistered and none is still
    /// running. Returns the state to keep; the module's handle can still submit until it
    /// returns.
    std::function<ModuleState(Module&)> stop{};
    /// Called instead of start when this definition replaces a running module of the same
    /// name, with the state the old version's stop hook returned. Without it, start is called
    /// and the state is dropped.
    std::function<void(Module&, std::span<const std::byte>)> reload{};
    /// Called once when the instance begins stopping, before it refuses any submission, so the
    /// module can stop what depends on the instance first; an instance-manager stops its child
    /// instances here. The module is still running and its handle can still submit. Not
    /// called if the module stops on its own first.
    std::function<void(Module&)> instance_stopping{};
};

namespace detail {
struct ModuleRecord;
} // namespace detail

/// A module's view of the instance it is registered in: it registers observers and submits
/// commands. Every command it submits is stamped with this module's name.
///
/// Handles are cheap to copy and all copies refer to one running module. Once the module
/// stops, every copy is retired: submit() is refused as ModuleStopped and observe() throws.
/// A module handle must not outlive its instance.
class Module {
public:
    /// The module's name, unique within its instance.
    [[nodiscard]] std::string_view name() const noexcept;

    /// The module's version, as its definition gave it.
    [[nodiscard]] std::string_view version() const noexcept;

    /// Registers an observer, in `stage`, for commands on `path` or anywhere in its subtree.
    ///
    /// Paths match by whole literal segments: an observer on `/chat` receives `/chat` and
    /// `/chat/say` but not `/chatter`, and `/` receives every command. No segment is a pattern.
    /// Within a stage, observers on shallower paths run first; `order` then orders observers
    /// on paths of the same depth, and registration order settles the rest.
    ///
    /// Throws std::logic_error if the module has begun stopping.
    ///
    /// Each stage of a command resolves its observers when the stage starts, so an observer
    /// registered while a command is being processed takes part from that command's next
    /// stage, never the stage already running.
    ///
    /// Returns an id that unobserve() takes to unregister this observer.
    ObserverId observe(Stage stage, std::string path, Observer observer, ObserverOrder order = {});

    /// Registers the observer `declaration` describes. See the other overload.
    ObserverId observe(ObserverDeclaration declaration);

    /// Unregisters this module's observer `id`. Returns false if this module has no observer
    /// registered under that id, as after an earlier unobserve or once the module stops.
    ///
    /// A command already in a stage that resolved the observer, but has not reached it, gets
    /// an "observer unavailable" failure mark instead, as when its module stops. A call
    /// already running finishes: unobserve does not wait for it.
    bool unobserve(ObserverId id);

    /// Submits a command and returns at once, without waiting for it to be processed.
    ///
    /// An accepted command waits in the instance's queue until a worker takes it. The payload
    /// is copied and conveyed to observers unchanged. A command with no matching observer is
    /// not an error.
    ///
    /// A command is refused if the module has stopped, if the instance is stopping, if the
    /// queue is at its capacity, or if `path` is under the reserved diagnostics prefix, checked
    /// in that order. A reserved-path refusal also emits a refusal diagnostic. The other
    /// refusals emit none, since queuing a diagnostic would defeat the refusal; the returned
    /// reason is the only report.
    ///
    /// The command is queued at `priority`, clamped to this module's manifest ceiling; both
    /// the request and the clamped priority appear in its metadata.
    ///
    /// A non-empty `serial_key` makes this command run one at a time with every other command
    /// carrying the same key, from any module. It never changes queue position: a command
    /// whose key is busy keeps its place, and workers take the next command they can run.
    /// Commands sharing a key therefore also run in priority order, first-in-first-out within
    /// a priority. An empty key, the default, means no key.
    Submission submit(std::string_view path, std::span<const std::byte> payload,
                      Priority priority = Priority::Normal, std::string_view serial_key = {});

private:
    friend class Instance;
    Module(Instance& instance, std::shared_ptr<detail::ModuleRecord> record);

    Instance* instance_;
    std::shared_ptr<detail::ModuleRecord> record_;
};

/// A running copy of the framework with its own set of registered modules.
///
/// The framework emits its own diagnostic commands under the reserved diagnostics prefix: one
/// for each failure mark and one for each refused submission. They are queued and observed
/// like any other command, at the priority of the command they report on. A failure in an
/// observer of a diagnostic is marked on that diagnostic but emits no further diagnostic.
///
/// Submitted commands wait in a queue that worker threads take highest priority first, and
/// first-in-first-out within a priority, skipping any command whose serial key is held by a
/// running command. One worker runs one command's observers one after another, so concurrency
/// is across commands only: observers and module state they share must be thread-safe.
class Instance {
public:
    explicit Instance(InstanceOptions options = {});

    /// Stops the instance, as stop() does. An exception from the handover is swallowed.
    ~Instance();
    Instance(const Instance&) = delete;
    Instance& operator=(const Instance&) = delete;
    Instance(Instance&&) = delete;
    Instance& operator=(Instance&&) = delete;

    /// Starts a module with no version and no hooks, under `name`, permitted what `manifest`
    /// allows, and returns its handle. The same as start_module with only those two set.
    ///
    /// Throws std::invalid_argument if a module with that name is already registered, or if
    /// the name is the framework's own submitter name.
    Module add_module(std::string name, Manifest manifest = {});

    /// Starts a module: registers its name and its declared observers, calls its start hook
    /// with its new handle, then emits a module start diagnostic. Returns the handle. Without a
    /// manifest the module may request at most Normal priority.
    ///
    /// Throws std::invalid_argument if a module with that name is already registered, or if
    /// the name is the framework's own submitter name. Rethrows what the start hook throws,
    /// after stopping the module again.
    Module start_module(ModuleDefinition definition);

    /// Stops the module `name` and returns the state its stop hook saved, or empty state
    /// without a stop hook:
    ///
    /// 1. Unregisters its observers. A command already in a stage that resolved one of them,
    ///    but has not reached it, gets an "observer unavailable" failure mark instead.
    /// 2. Drains: waits until none of its observers is still running.
    /// 3. Calls its stop hook.
    /// 4. Retires its handles, frees its name and emits a module stop diagnostic.
    ///
    /// Commands the module submitted earlier stay queued. Throws std::invalid_argument if no
    /// module of that name is running, and std::logic_error if called from one of that
    /// module's own observers, which would wait on itself. Rethrows what the stop hook throws,
    /// after finishing step 4.
    ModuleState stop_module(std::string_view name);

    /// Replaces the running module of the same name with `replacement`: stops the old one as
    /// stop_module does, then starts the replacement as start_module does, calling its reload
    /// hook with the saved state. The two versions never run at the same time; commands routed
    /// between the stop and the start find no observer of that module.
    ///
    /// Throws std::invalid_argument if no module of that name is running, and std::logic_error
    /// if called from one of its own observers. If either hook throws, the exception reaches
    /// the caller and no version of the module is left running.
    Module reload_module(ModuleDefinition replacement);

    /// Blocks until the queue is empty and no worker is running a command.
    ///
    /// For hosts and tests. Must not be called from an observer, which would wait on itself.
    void wait_until_idle();

    /// Sets who receives the commands still waiting when the instance stops: normally the
    /// core module that persists or drops them. Replaces any earlier receiver.
    void set_handover(Handover handover);

    /// Stops the instance, losing no accepted command:
    ///
    /// 0. Calls the instance_stopping hook of every running module that has one, newest
    ///    module first. Submissions are still accepted while they run, so an instance-manager
    ///    stops its children, and they report upward, before this instance refuses anything.
    /// 1. Refuses every new submission as Stopping.
    /// 2. Lets every worker finish the command it is running. Diagnostics those commands emit
    ///    are still queued.
    /// 3. With a handover set, calls it once, on this thread, with every command still waiting.
    ///    Without one, the workers first run the queue until it is empty.
    ///
    /// Returns when the workers have stopped and the handover has returned. Later calls do
    /// nothing. Must not be called from an observer, which would wait on itself.
    ///
    /// If an instance_stopping hook throws, the remaining hooks still run and the instance
    /// still stops; the first such exception then reaches the caller, unless the handover
    /// throws, whose exception wins.
    void stop();

private:
    friend class Module;
    struct Impl;

    /// Starts a module, calling its reload hook with `saved` if that is set.
    Module start(const ModuleDefinition& definition, const ModuleState* saved);
    ModuleState stop(std::string_view name, bool reload);
    /// Calls every running module's instance_stopping hook, newest first. Returns the first
    /// exception a hook threw, if any.
    std::exception_ptr announce_stopping();

    std::unique_ptr<Impl> impl_;
};

} // namespace phalanx

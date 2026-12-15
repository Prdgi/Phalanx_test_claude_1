#pragma once

#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace phalanx {

/// A unique id the framework stamps on every command it accepts.
struct CommandId {
    std::uint64_t value = 0;

    friend auto operator<=>(const CommandId&, const CommandId&) = default;
};

/// The level that decides where a command waits in the queue, lowest first.
///
/// Workers take the oldest command of the highest priority waiting.
enum class Priority {
    VeryLow,
    Low,
    Normal,
    High,
    VeryHigh,
    Immediate,
};

/// The entries a command carries beside its payload.
///
/// The framework stamps a unique id, the submitting module and the priority the command was
/// queued at. The submitter sets the priority it requested and an optional serial key.
struct Metadata {
    CommandId id;
    std::string_view submitter;
    /// The priority the submitter asked for.
    Priority requested_priority = Priority::Normal;
    /// The priority the command was queued at: the request, clamped to the submitting module's
    /// ceiling. Lower than `requested_priority` only if the request was clamped.
    Priority priority = Priority::Normal;
    /// The serial key the submitter set, or empty for none. Commands sharing a key never run
    /// at the same time.
    std::string_view serial_key;
    /// The id of the original command this follow-on was attached to, or nothing if a module
    /// submitted it.
    std::optional<CommandId> follows;
    /// How many follow-ons separate this command from the submitted command that began its
    /// chain: zero for a submitted command, one for its follow-ons, and so on.
    std::size_t follow_on_depth = 0;
};

/// The most follow-ons one chain may hold. A command at this depth cannot attach another.
///
/// Fixed for now; cycle detection for follow-on chains is deferred.
inline constexpr std::size_t follow_on_depth_limit = 16;

/// The named steps of command processing, in the fixed order they run.
///
/// Every observer of one stage runs before any observer of the next. Modules cannot add stages.
enum class Stage {
    Gate,     ///< Permission checks.
    Prepare,  ///< Transforming the command.
    Handle,   ///< The main work.
    Conclude, ///< Logging and audit.
};

/// A record that one observer failed while processing a command.
///
/// Observers cannot abort a command. When an observer throws, or marks a failure through
/// Context::mark_failure, the framework records a failure mark and carries on with the
/// remaining observers.
struct FailureMark {
    /// The module whose observer failed.
    std::string module;
    /// The stage the observer was registered in.
    Stage stage;
    /// The path the observer was registered on, which may be an ancestor of the command's path.
    std::string path;
    /// Why it failed: the reason given to Context::mark_failure, the exception's message, or a
    /// fixed text for exceptions without one.
    std::string reason;
};

namespace detail {
struct ContextAccess;
} // namespace detail

/// The entry name that, by convention, holds a command's main outcome.
///
/// The framework gives it no special treatment: each module writes its own `result`, and a
/// reader names the module whose outcome it wants. Agreeing on the name lets modules find the
/// outcome without knowing each other's entry names.
inline constexpr std::string_view result_entry = "result";

/// The shared store, separate from the read-only payload, that observers read and write while
/// one command is processed.
///
/// Entries are named byte values, scoped by the module that wrote them: an entry is found by
/// its writer's name and its own name, so two modules may each have an entry of the same name
/// without touching each other's. Any observer can read any entry; only observers of the
/// writing module can change it. The framework never interprets an entry's value.
///
/// The context also holds the command's failure marks, which only the framework records.
///
/// An observer may attach follow-on commands through the context. Each is queued once, after
/// the command's Conclude stage. A follow-on's own context starts empty, and original() gives
/// a read-only copy of the original command's context: its entries and failure marks as they
/// stood when its stages finished.
///
/// A context lives for one command and starts empty. Views it returns are valid only during
/// the observer's call, and an entry view only until that entry is written again.
class Context {
public:
    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;
    Context(Context&&) = delete;
    Context& operator=(Context&&) = delete;
    ~Context() = default;

    /// Writes the entry `name` of the calling observer's module, replacing any earlier value.
    ///
    /// Throws std::invalid_argument if `name` is empty; like any exception an observer lets
    /// escape, it becomes a failure mark.
    void write(std::string_view name, std::span<const std::byte> value);

    /// Writes `text` as the bytes of the entry `name`. See the other overload.
    void write(std::string_view name, std::string_view text);

    /// The value of the entry `name` written by `module`, or nothing if it has not written one.
    [[nodiscard]] std::optional<std::span<const std::byte>> read(std::string_view module,
                                                                 std::string_view name) const;

    /// The modules that have written an entry named `name`, in the order each first wrote it.
    ///
    /// Lets a reader find every module's `result` without knowing in advance which modules
    /// handled the command. The views are valid only during the observer's call.
    [[nodiscard]] std::vector<std::string_view> writers(std::string_view name) const;

    /// The failure marks recorded so far for this command, oldest first. An observer sees the
    /// marks of every observer that ran before it, never its own.
    [[nodiscard]] std::span<const FailureMark> failures() const noexcept { return failures_; }

    /// Attaches a follow-on command on `path`, carrying a copy of `payload`.
    ///
    /// The follow-on is queued once, after this command's Conclude stage, at this command's
    /// priority and with its serial key. Its submitter is the calling observer's module, and
    /// its metadata records this command's id. Follow-ons attached by several observers are
    /// queued in the order they were attached; a follow-on stays attached even if its observer
    /// later throws. Follow-ons are never refused for a full queue or a stopping instance,
    /// since they finish the work of a command already accepted.
    ///
    /// Throws std::invalid_argument if `path` is under the reserved diagnostics prefix, and
    /// std::length_error if this command is already at follow_on_depth_limit. Like any
    /// exception an observer lets escape, either becomes a failure mark.
    void attach_follow_on(std::string_view path, std::span<const std::byte> payload);

    /// Attaches a follow-on carrying `text` as its payload. See the other overload.
    void attach_follow_on(std::string_view path, std::string_view text);

    /// Marks the calling observer as failed, for `reason`, without throwing.
    ///
    /// The mark names the observer's module, stage and registered path, as a thrown exception's
    /// mark would. It is recorded once the observer returns, so like every mark it is seen by
    /// later observers and never by the observer itself, and it emits a failure diagnostic.
    /// An observer may mark more than one failure; marks it makes come before the mark for an
    /// exception it then throws.
    void mark_failure(std::string_view reason);

    /// A read-only copy of the original command's context if this command is a follow-on, or
    /// null if a module submitted it. Valid only during the observer's call.
    [[nodiscard]] const Context* original() const noexcept { return original_.get(); }

private:
    friend struct detail::ContextAccess;
    Context() = default;

    struct FollowOn {
        std::string module;
        std::string path;
        std::vector<std::byte> payload;
    };

    struct Entry {
        std::string module;
        std::string name;
        std::vector<std::byte> value;
    };

    [[nodiscard]] const Entry* find(std::string_view module, std::string_view name) const;

    /// The module whose observer is running, which every write is scoped to.
    std::string_view writer_;
    std::vector<Entry> entries_;
    std::vector<FailureMark> failures_;
    /// Reasons the running observer marked through mark_failure, recorded once it returns.
    std::vector<std::string> marked_;
    /// Follow-ons attached so far, in attach order, queued once the command's stages finish.
    std::vector<FollowOn> follow_ons_;
    /// The depth of the command this context belongs to; see Metadata::follow_on_depth.
    std::size_t depth_ = 0;
    std::shared_ptr<const Context> original_;
};

/// A command as an observer sees it: a path, a read-only payload, metadata and the context.
///
/// The framework owns the memory behind every view; the views are valid only during the
/// observer's call. The framework never interprets the payload, and no observer can change it:
/// data meant for later observers goes in the context.
struct Command {
    std::string_view path;
    std::span<const std::byte> payload;
    const Metadata& metadata;
    /// The command's shared store, which writes as the observer's own module.
    Context& context;
};

/// Optional ordering of an observer against other modules' observers in the same stage.
///
/// A constraint applies only between observers on paths of the same depth: stage order and
/// path depth always decide first. A constraint naming a module with no observer in that tier
/// is ignored. If constraints form a cycle, registration order breaks it.
struct ObserverOrder {
    /// Run before the observers of these modules.
    std::vector<std::string> run_before{};
    /// Run after the observers of these modules.
    std::vector<std::string> run_after{};
};

/// A handler that a module registers with the framework to handle a command.
using Observer = std::function<void(const Command&)>;

} // namespace phalanx

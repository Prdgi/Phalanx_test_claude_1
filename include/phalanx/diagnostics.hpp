#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "phalanx/command.hpp"

namespace phalanx {

/// The path prefix the framework reserves for its own diagnostic commands.
///
/// Only the framework submits commands on this path or in its subtree; a module's submission
/// there is refused. Diagnostics are otherwise ordinary commands: any module observes them
/// like any other path, and an observer on `/` receives them too.
inline constexpr std::string_view diagnostics_prefix = "/phalanx";

/// The path of the diagnostic the framework emits for every failure mark.
inline constexpr std::string_view failure_diagnostic_path = "/phalanx/failure";

/// The path of the diagnostic the framework emits when it refuses a submission.
inline constexpr std::string_view refusal_diagnostic_path = "/phalanx/refusal";

/// The path of the diagnostic the framework emits when a module starts, including the new
/// version of a reloaded module.
inline constexpr std::string_view module_start_diagnostic_path = "/phalanx/module/start";

/// The path of the diagnostic the framework emits when a module stops, including the old
/// version of a reloaded module.
inline constexpr std::string_view module_stop_diagnostic_path = "/phalanx/module/stop";

/// The submitter stamped on diagnostics. No module may be registered under this name.
inline constexpr std::string_view framework_submitter = "phalanx";

/// Why the framework refused a submitted command.
enum class RefusalReason {
    Stopping,      ///< The instance is stopping and accepts no new commands.
    ReservedPath,  ///< The path is under the reserved diagnostics prefix.
    QueueFull,     ///< The queue already holds as many waiting commands as the instance allows.
    ModuleStopped, ///< The submitting module has stopped; its handle submits nothing more.
};

/// What a failure diagnostic reports: one failure mark on one command.
struct FailureDiagnostic {
    /// The id of the command an observer failed on.
    CommandId command;
    /// The path of that command.
    std::string command_path;
    /// The failure mark recorded on it.
    FailureMark mark;
};

/// What a refusal diagnostic reports: one submission the framework refused.
struct RefusalDiagnostic {
    /// The module that submitted the refused command.
    std::string module;
    /// The path it submitted on.
    std::string path;
    RefusalReason reason = RefusalReason::ReservedPath;
};

/// What a module start or stop diagnostic reports.
struct ModuleDiagnostic {
    /// The module's name.
    std::string module;
    /// The version of the module that started or stopped.
    std::string version;
    /// True if the start or stop was part of a reload.
    bool reload = false;
};

/// Reads a failure diagnostic, or nothing if `command` is not one the framework emitted.
///
/// The payload is text the framework writes; this is the supported way to read it.
[[nodiscard]] std::optional<FailureDiagnostic> read_failure_diagnostic(const Command& command);

/// Reads a refusal diagnostic, or nothing if `command` is not one the framework emitted.
[[nodiscard]] std::optional<RefusalDiagnostic> read_refusal_diagnostic(const Command& command);

/// Reads a module start or stop diagnostic, or nothing if `command` is not one the framework
/// emitted. Which of the two it is shows in the command's path.
[[nodiscard]] std::optional<ModuleDiagnostic> read_module_diagnostic(const Command& command);

} // namespace phalanx

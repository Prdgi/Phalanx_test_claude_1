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

/// The submitter stamped on diagnostics. No module may be registered under this name.
inline constexpr std::string_view framework_submitter = "phalanx";

/// Why the framework refused a submitted command.
enum class RefusalReason {
    Stopping,     ///< The instance is stopping and accepts no new commands.
    ReservedPath, ///< The path is under the reserved diagnostics prefix.
    QueueFull,    ///< The queue already holds as many waiting commands as the instance allows.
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

/// Reads a failure diagnostic, or nothing if `command` is not one the framework emitted.
///
/// The payload is text the framework writes; this is the supported way to read it.
[[nodiscard]] std::optional<FailureDiagnostic> read_failure_diagnostic(const Command& command);

/// Reads a refusal diagnostic, or nothing if `command` is not one the framework emitted.
[[nodiscard]] std::optional<RefusalDiagnostic> read_refusal_diagnostic(const Command& command);

} // namespace phalanx

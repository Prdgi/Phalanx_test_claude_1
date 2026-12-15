#pragma once

#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>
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

/// The entries a command carries beside its payload.
///
/// For now only the entries the framework stamps: a unique id and the submitting module.
struct Metadata {
    CommandId id;
    std::string_view submitter;
};

/// A command as an observer sees it: a path, a payload and metadata.
///
/// The framework owns the memory behind every view; the views are valid only during the
/// observer's call. The framework never interprets the payload.
struct Command {
    std::string_view path;
    std::span<const std::byte> payload;
    const Metadata& metadata;
};

/// The named steps of command processing, in the fixed order they run.
///
/// Every observer of one stage runs before any observer of the next. Modules cannot add stages.
enum class Stage {
    Gate,     ///< Permission checks.
    Prepare,  ///< Transforming the command.
    Handle,   ///< The main work.
    Conclude, ///< Logging and audit.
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

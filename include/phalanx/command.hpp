#pragma once

#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string_view>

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

/// The named steps of command processing. Only Handle exists so far.
enum class Stage {
    Handle,
};

/// A handler that a module registers with the framework to handle a command.
using Observer = std::function<void(const Command&)>;

} // namespace phalanx

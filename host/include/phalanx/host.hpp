#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "phalanx/instance.hpp"
#include "phalanx/instance_manager.hpp"

/// Starting a first instance, the same way for a standalone executable and an embedding
/// application.
///
/// A host creates the instance, then a Host on it registers the core modules and submits one
/// start command whose payload is the startup description. The framework never reads a file:
/// whoever holds the description (a file the executable read, a string the application built)
/// passes it as text.
///
/// A startup description is text, one directive per line. Blank lines and lines starting with
/// `#` are skipped, and surrounding spaces are trimmed. The one directive so far:
///
///     load <library>                    Load the module in that shared library.
///     load --ceiling <level> <library>  The same, permitted up to that priority.
///
/// The library is the rest of the line, so it may contain spaces. A level is one of
/// very-low, low, normal, high, very-high or immediate; without one the module may request at
/// most normal. Each directive is carried out in order. A line that cannot be carried out is a
/// problem: it is reported, marked as a failure on the start command, and the rest still run.
namespace phalanx::host {

/// The name the host runs under as a module in its instance.
inline constexpr std::string_view module_name = "host";

/// The path of the start command. Only the host module's own start command is carried out.
inline constexpr std::string_view start_path = "/host/start";

/// What carrying out a startup description did.
struct StartReport {
    /// The names of the modules started, in order.
    std::vector<std::string> started;
    /// One readable line for each directive that could not be carried out, in order.
    std::vector<std::string> problems;

    [[nodiscard]] bool ok() const noexcept { return problems.empty(); }
};

namespace detail {
struct HostState;
} // namespace detail

/// The host's part in its instance: it registers the core modules, and its module carries out
/// the start command.
///
/// Must not outlive its instance. Not copyable.
class Host {
public:
    /// Registers the core modules in `instance`: the instance-manager, and the host module
    /// that carries out start commands through the module-manager.
    ///
    /// Throws std::invalid_argument if either name is already taken.
    explicit Host(Instance& instance);

    Host(const Host&) = delete;
    Host& operator=(const Host&) = delete;
    Host(Host&&) = delete;
    Host& operator=(Host&&) = delete;
    ~Host();

    /// Submits the start command carrying `description` and blocks until it has been carried
    /// out. Must not be called from an observer, which would wait on itself.
    ///
    /// If the start command is refused, as when the instance is stopping, the report holds
    /// that one problem.
    StartReport start(std::string_view description);

    /// The host's module, through which it submits commands.
    [[nodiscard]] Module& module() noexcept;

    /// The instance-manager, through which the host spawns child instances.
    [[nodiscard]] instance_manager::InstanceManager& instances() noexcept;

private:
    std::shared_ptr<detail::HostState> state_;
};

} // namespace phalanx::host

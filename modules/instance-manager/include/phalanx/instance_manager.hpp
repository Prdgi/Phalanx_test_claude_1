#pragma once

#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "phalanx/instance.hpp"

/// The instance-manager core module: spawns in-process child instances and is the only channel
/// between a parent instance and its children (ADR 0002).
///
/// A child is an ordinary instance with its own queue, workers and modules. The parent takes
/// part in it as a module, through the same Instance::start_module an embedding application
/// uses, and submits commands down through that module's handle. The child has no handle to
/// its parent: the only way up is one observer the instance-manager registers in the child,
/// which passes up only the commands its filter accepts.
namespace phalanx::instance_manager {

/// The name the instance-manager runs under in its instance.
inline constexpr std::string_view module_name = "instance-manager";

/// The reason on the failure mark of a command the upward observer rejects.
inline constexpr std::string_view rejected_reason = "rejected by the upward observer";

/// Decides whether the upward observer passes a child's command up to the parent. It runs on
/// the child's workers, so it must be thread-safe. If it throws, the command is rejected and
/// the exception becomes the failure mark.
using UpwardFilter = std::function<bool(const Command&)>;

/// How a child's commands reach its parent.
struct Upward {
    /// The path in the child whose subtree the upward observer receives, in the Handle stage.
    std::string child_path = "/parent";
    /// The path in the parent that accepted commands are submitted under, with the rest of the
    /// child path after `child_path` appended. Empty means `/children/<child name>`.
    std::string parent_path{};
    /// Returns true to pass a command up. Without a filter every command is rejected.
    UpwardFilter accept{};
};

/// Everything needed to spawn a child instance.
struct ChildDefinition {
    /// Unique among this instance-manager's children. Must not be empty or contain `/`.
    std::string name;
    InstanceOptions options{};
    /// The name the parent goes by as a module in the child.
    std::string parent_module = "parent";
    /// What the parent, as a module in the child, may do there.
    Manifest parent_manifest{};
    /// Modules started in the child after the parent's module, in this order. Each one's
    /// manifest sets its priority ceiling in the child.
    std::vector<ModuleDefinition> modules{};
    Upward upward{};
};

/// A running child instance, as its parent sees it.
class Child {
public:
    [[nodiscard]] std::string_view name() const noexcept { return name_; }

    /// The child instance itself, for its host: to wait until it is idle, or start more modules.
    [[nodiscard]] Instance& instance() noexcept { return *instance_; }

    /// The parent's module in the child. Commands it submits go down into the child.
    [[nodiscard]] Module& parent() noexcept { return *parent_; }

private:
    friend class InstanceManager;
    Child() = default;

    std::string name_;
    std::unique_ptr<Instance> instance_;
    std::unique_ptr<Module> parent_;
};

namespace detail {
struct ManagerState;
} // namespace detail

/// Spawns and stops child instances of the instance it runs in.
///
/// Start it with `instance.start_module(manager.definition())`; it then spawns children until
/// its module stops or its instance begins stopping. Either one stops every child first,
/// newest first, and destroys it. A child's own instance-manager stops its children in turn,
/// so a stop runs from the deepest instance up.
///
/// Every command the upward observer accepts is submitted in the parent by this module, at the
/// child command's priority clamped to this module's ceiling, without its serial key, since
/// keys are scoped to one instance.
///
/// Copies share one manager. Thread-safe, but spawn and stop_child must not be called from an
/// observer of the child concerned, which would wait on itself.
class InstanceManager {
public:
    InstanceManager();

    /// The module to start in the parent instance, permitted what `manifest` allows. A manager
    /// runs in one instance at a time.
    [[nodiscard]] ModuleDefinition definition(Manifest manifest = {}) const;

    /// Spawns a child: creates the instance, starts the parent's module in it with the upward
    /// observer, then starts `definition.modules` in order. Returns the child, valid until it
    /// stops.
    ///
    /// Throws std::logic_error if the manager's module is not running, std::invalid_argument
    /// for a bad or taken name, and rethrows what starting a module throws, after stopping the
    /// child again.
    Child& spawn(ChildDefinition definition);

    /// Stops the child `name` and its own children, then destroys it. Throws
    /// std::invalid_argument if there is no such child.
    void stop_child(std::string_view name);

    /// The running child `name`, or null.
    [[nodiscard]] Child* find(std::string_view name) const;

    /// The names of the running children, oldest first.
    [[nodiscard]] std::vector<std::string> children() const;

private:
    std::shared_ptr<detail::ManagerState> state_;
};

} // namespace phalanx::instance_manager

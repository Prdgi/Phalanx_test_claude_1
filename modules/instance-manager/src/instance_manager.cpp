#include "phalanx/instance_manager.hpp"

#include <algorithm>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <utility>

#include "phalanx/diagnostics.hpp"

namespace phalanx::instance_manager {

namespace detail {

/// What every copy of one manager shares, and what its module's hooks hold.
struct ManagerState {
    mutable std::mutex mutex;
    /// The manager's module in the parent while it runs; the only handle children's commands
    /// go up through. Cleared when it stops, which also breaks the cycle through its hooks.
    std::optional<Module> self;
    /// Running children, oldest first.
    std::vector<std::unique_ptr<Child>> children;

    /// Takes every child out and the module handle with it, so nothing more is spawned.
    std::vector<std::unique_ptr<Child>> close() {
        const std::scoped_lock lock{mutex};
        self.reset();
        return std::exchange(children, {});
    }
};

} // namespace detail

namespace {

using detail::ManagerState;

/// Stops and destroys children newest first; each child's own instance-manager stops its
/// children while it stops.
void stop_all(std::vector<std::unique_ptr<Child>> children) {
    while (!children.empty()) {
        children.back()->instance().stop();
        children.pop_back();
    }
}

std::string_view refusal_name(RefusalReason reason) {
    switch (reason) {
    case RefusalReason::Stopping:
        return "the parent is stopping";
    case RefusalReason::ReservedPath:
        return "the path is reserved in the parent";
    case RefusalReason::QueueFull:
        return "the parent's queue is full";
    case RefusalReason::ModuleStopped:
        return "the instance-manager has stopped";
    }
    return "the parent refused it";
}

/// The running child `name` in `state`, or null. Needs state.mutex held.
Child* find_child(const ManagerState& state, std::string_view name) {
    const auto found = std::find_if(state.children.begin(), state.children.end(),
                                    [&](const auto& running) { return running->name() == name; });
    return found == state.children.end() ? nullptr : found->get();
}

/// Joins `prefix` and the part of `path` below `base`, both whole-segment paths.
std::string translate(std::string_view base, std::string_view path, std::string_view prefix) {
    std::string_view rest = base == "/" ? path : path.substr(base.size());
    if (rest == "/") {
        rest = {};
    }
    if (prefix == "/") {
        return rest.empty() ? std::string{"/"} : std::string{rest};
    }
    return std::string{prefix} + std::string{rest};
}

/// The one observer the instance-manager registers in a child: passes up what `accept`
/// accepts, through the manager's module in the parent, and marks the rest failed.
Observer upward_observer(Module up, Upward upward, std::string parent_module) {
    return [up, upward = std::move(upward),
            parent_module = std::move(parent_module)](const Command& command) mutable {
        // Commands the parent sent down are not echoed back up.
        if (command.metadata.submitter == parent_module) {
            return;
        }
        if (!upward.accept || !upward.accept(command)) {
            command.context.mark_failure(rejected_reason);
            return;
        }
        const Submission submission =
            up.submit(translate(upward.child_path, command.path, upward.parent_path),
                      command.payload, command.metadata.priority);
        if (!submission.accepted()) {
            command.context.mark_failure(std::string{"the parent refused it: "} +
                                         std::string{refusal_name(submission.reason)});
        }
    };
}

} // namespace

InstanceManager::InstanceManager() : state_(std::make_shared<ManagerState>()) {}

ModuleDefinition InstanceManager::definition(Manifest manifest) const {
    const std::shared_ptr<ManagerState> state = state_;
    return {
        .name = std::string{module_name},
        .manifest = manifest,
        .start =
            [state](Module& module) {
                const std::scoped_lock lock{state->mutex};
                if (state->self) {
                    throw std::logic_error("this instance-manager is already running");
                }
                state->self = module;
            },
        .stop =
            [state](Module&) {
                stop_all(state->close());
                return ModuleState{};
            },
        .instance_stopping = [state](Module&) { stop_all(state->close()); },
    };
}

Child& InstanceManager::spawn(ChildDefinition definition) {
    if (definition.name.empty() || definition.name.find('/') != std::string::npos) {
        throw std::invalid_argument("a child's name must not be empty or contain '/'");
    }
    std::optional<Module> up;
    {
        const std::scoped_lock lock{state_->mutex};
        if (!state_->self) {
            throw std::logic_error("the instance-manager is not running");
        }
        if (find_child(*state_, definition.name) != nullptr) {
            throw std::invalid_argument("a child named '" + definition.name +
                                        "' is already running");
        }
        up = state_->self;
    }

    Upward upward = std::move(definition.upward);
    if (upward.parent_path.empty()) {
        upward.parent_path = "/children/" + definition.name;
    }
    const std::string child_path = upward.child_path;

    std::unique_ptr<Child> child{new Child};
    child->name_ = definition.name;
    child->instance_ = std::make_unique<Instance>(definition.options);
    child->parent_ = std::make_unique<Module>(child->instance_->start_module({
        .name = definition.parent_module,
        .manifest = definition.parent_manifest,
        .observers = {{Stage::Handle, child_path,
                       upward_observer(*up, std::move(upward), definition.parent_module)}},
    }));
    // A module that fails to start leaves the child to be stopped and destroyed here.
    for (ModuleDefinition& module : definition.modules) {
        child->instance_->start_module(std::move(module));
    }

    const std::scoped_lock lock{state_->mutex};
    if (!state_->self) {
        // The manager stopped while the child was spawning; the child goes with it.
        throw std::logic_error("the instance-manager stopped while spawning");
    }
    if (find_child(*state_, definition.name) != nullptr) {
        throw std::invalid_argument("a child named '" + definition.name + "' is already running");
    }
    state_->children.push_back(std::move(child));
    return *state_->children.back();
}

void InstanceManager::stop_child(std::string_view name) {
    std::unique_ptr<Child> child;
    {
        const std::scoped_lock lock{state_->mutex};
        const auto found =
            std::find_if(state_->children.begin(), state_->children.end(),
                         [&](const auto& running) { return running->name_ == name; });
        if (found == state_->children.end()) {
            throw std::invalid_argument("no child named '" + std::string{name} + "' is running");
        }
        child = std::move(*found);
        state_->children.erase(found);
    }
    child->instance().stop();
}

Child* InstanceManager::find(std::string_view name) const {
    const std::scoped_lock lock{state_->mutex};
    return find_child(*state_, name);
}

std::vector<std::string> InstanceManager::children() const {
    const std::scoped_lock lock{state_->mutex};
    std::vector<std::string> names;
    for (const auto& child : state_->children) {
        names.push_back(child->name_);
    }
    return names;
}

} // namespace phalanx::instance_manager

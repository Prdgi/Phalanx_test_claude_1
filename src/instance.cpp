#include "phalanx/instance.hpp"

#include <algorithm>
#include <array>
#include <exception>
#include <map>
#include <optional>
#include <stdexcept>
#include <unordered_set>
#include <utility>
#include <vector>

namespace phalanx {

namespace {

struct Registration {
    Stage stage;
    std::string path;
    std::string module;
    Observer observer;
    ObserverOrder order;
};

/// An observer resolved for one stage, with what a failure mark needs to name it.
struct ResolvedObserver {
    std::string module;
    std::string path;
    Observer observer;
};

constexpr std::array all_stages{Stage::Gate, Stage::Prepare, Stage::Handle, Stage::Conclude};

/// True if an observer on `observed` receives a command on `path`: the same path, or one in its
/// subtree, compared by whole literal segments.
bool in_subtree(std::string_view observed, std::string_view path) {
    if (observed == "/") {
        return true;
    }
    if (!path.starts_with(observed)) {
        return false;
    }
    return path.size() == observed.size() || path[observed.size()] == '/';
}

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

    std::unordered_set<std::string> module_names;
    std::vector<Registration> registrations;
    std::uint64_t last_id = 0;

    /// The observers for `path` in `stage`, in the order they run: shallower paths first, then
    /// run-before and run-after, then registration order. Copied, so an observer that
    /// registers while running cannot invalidate the list being walked.
    std::vector<ResolvedObserver> resolve(Stage stage, std::string_view path) const {
        std::map<std::size_t, std::vector<const Registration*>> tiers;
        for (const auto& registration : registrations) {
            if (registration.stage == stage && in_subtree(registration.path, path)) {
                tiers[depth_of(registration.path)].push_back(&registration);
            }
        }
        std::vector<ResolvedObserver> observers;
        for (const auto& tier : tiers) {
            for (const Registration* registration : order_tier(tier.second)) {
                observers.push_back(
                    {registration->module, registration->path, registration->observer});
            }
        }
        return observers;
    }

    CommandId submit(std::string_view submitter, std::string_view path,
                     std::span<const std::byte> payload) {
        const CommandId id{++last_id};

        // The framework owns the command's memory for the duration of processing.
        const std::string owned_path{path};
        const std::vector<std::byte> owned_payload(payload.begin(), payload.end());
        const std::string owned_submitter{submitter};
        const Metadata metadata{id, owned_submitter};
        std::vector<FailureMark> failures;

        // Each stage resolves its observers when it starts.
        for (const Stage stage : all_stages) {
            for (const auto& resolved : resolve(stage, owned_path)) {
                const Command command{owned_path, owned_payload, metadata, failures};
                if (auto reason = run_observer(resolved.observer, command)) {
                    failures.push_back({resolved.module, stage, resolved.path, std::move(*reason)});
                }
            }
        }
        return id;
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

Instance::Instance() : impl_(std::make_unique<Impl>()) {}

Instance::~Instance() = default;

Module Instance::add_module(std::string name) {
    if (!impl_->module_names.insert(name).second) {
        throw std::invalid_argument("a module named '" + name +
                                    "' is already registered in this instance");
    }
    return Module{*this, std::move(name)};
}

Module::Module(Instance& instance, std::string name)
    : instance_(&instance), name_(std::move(name)) {}

void Module::observe(Stage stage, std::string path, Observer observer, ObserverOrder order) {
    instance_->impl_->registrations.push_back(
        {stage, std::move(path), name_, std::move(observer), std::move(order)});
}

CommandId Module::submit(std::string_view path, std::span<const std::byte> payload) {
    return instance_->impl_->submit(name_, path, payload);
}

} // namespace phalanx

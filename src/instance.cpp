#include "phalanx/instance.hpp"

#include <stdexcept>
#include <unordered_set>
#include <utility>
#include <vector>

namespace phalanx {

namespace {

struct Registration {
    Stage stage;
    std::string path;
    Observer observer;
};

} // namespace

struct Instance::Impl {
    std::unordered_set<std::string> module_names;
    std::vector<Registration> registrations;
    std::uint64_t last_id = 0;

    CommandId submit(std::string_view submitter, std::string_view path,
                     std::span<const std::byte> payload) {
        const CommandId id{++last_id};

        // The framework owns the command's memory for the duration of processing.
        const std::string owned_path{path};
        const std::vector<std::byte> owned_payload(payload.begin(), payload.end());
        const std::string owned_submitter{submitter};
        const Metadata metadata{id, owned_submitter};
        const Command command{owned_path, owned_payload, metadata};

        // Resolve first, so an observer that registers or submits while running cannot
        // invalidate the list being walked.
        std::vector<Observer> matching;
        for (const auto& registration : registrations) {
            if (registration.stage == Stage::Handle && registration.path == path) {
                matching.push_back(registration.observer);
            }
        }
        for (const auto& observer : matching) {
            observer(command);
        }
        return id;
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

void Module::observe(Stage stage, std::string path, Observer observer) {
    instance_->impl_->registrations.push_back({stage, std::move(path), std::move(observer)});
}

CommandId Module::submit(std::string_view path, std::span<const std::byte> payload) {
    return instance_->impl_->submit(name_, path, payload);
}

} // namespace phalanx

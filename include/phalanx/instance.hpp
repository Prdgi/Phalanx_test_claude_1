#pragma once

#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "phalanx/command.hpp"

namespace phalanx {

class Instance;

/// A module's view of the instance it is registered in: it registers observers and submits
/// commands. Every command it submits is stamped with this module's name.
///
/// A module handle must not outlive its instance.
class Module {
public:
    /// The module's name, unique within its instance.
    [[nodiscard]] std::string_view name() const noexcept { return name_; }

    /// Registers an observer, in `stage`, for commands on `path` or anywhere in its subtree.
    ///
    /// Paths match by whole literal segments: an observer on `/chat` receives `/chat` and
    /// `/chat/say` but not `/chatter`, and `/` receives every command. No segment is a pattern.
    /// Within a stage, observers on shallower paths run first; `order` then orders observers
    /// on paths of the same depth, and registration order settles the rest.
    void observe(Stage stage, std::string path, Observer observer, ObserverOrder order = {});

    /// Submits a command and returns the unique id the framework stamped on it.
    ///
    /// The payload is copied and conveyed to observers unchanged. A command with no matching
    /// observer is not an error. Processing is synchronous for now.
    CommandId submit(std::string_view path, std::span<const std::byte> payload);

private:
    friend class Instance;
    Module(Instance& instance, std::string name);

    Instance* instance_;
    std::string name_;
};

/// A running copy of the framework with its own set of registered modules.
class Instance {
public:
    Instance();
    ~Instance();
    Instance(const Instance&) = delete;
    Instance& operator=(const Instance&) = delete;
    Instance(Instance&&) = delete;
    Instance& operator=(Instance&&) = delete;

    /// Registers a module under `name` and returns its handle.
    ///
    /// Throws std::invalid_argument if a module with that name is already registered.
    Module add_module(std::string name);

private:
    friend class Module;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace phalanx

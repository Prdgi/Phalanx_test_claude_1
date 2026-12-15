#pragma once

#include <filesystem>
#include <optional>
#include <string>

#include "phalanx/instance.hpp"

/// The module-manager core module: starts modules that live in shared libraries.
///
/// A loadable module exports the manifest function the C boundary names
/// (PHALANX_MANIFEST_SYMBOL). The framework never opens a file or a library itself; this core
/// module does, and hands the framework an ordinary module definition.
namespace phalanx::module_manager {

/// Why a library was not loaded as a module.
enum class LoadRefusal {
    LibraryUnavailable,  ///< The library could not be opened.
    NoManifest,          ///< The library exports no manifest function, or it returned none.
    UnsupportedBoundary, ///< The module was built for a boundary version this framework refuses.
    InvalidManifest,     ///< The manifest is malformed, such as an empty name or a bad observer.
    NameTaken,           ///< A module of that name is already running, or the name is reserved.
};

/// What loading a library returned.
struct LoadResult {
    /// The started module's handle, if it was loaded.
    std::optional<Module> module;
    /// Why it was refused. Meaningful only if it was refused.
    LoadRefusal refusal = LoadRefusal::LibraryUnavailable;
    /// A readable reason. Empty if it was loaded.
    std::string reason;

    [[nodiscard]] bool loaded() const noexcept { return module.has_value(); }
};

/// Loads the module in the shared library at `library` into `instance`, permitted what
/// `permissions` allows:
///
/// 1. Opens the library and calls its manifest function.
/// 2. Refuses a boundary version this framework does not support, before reading the rest.
/// 3. Starts the module under the manifest's name and version, calls its connect function, then
///    registers the observers its manifest declares, in order.
///
/// The library stays loaded until the framework has released every observer it registered,
/// which happens once the module stops (Instance::stop_module) and no command still holds
/// one, or when the instance is destroyed. Stopping the module is how a host unloads it.
///
/// Never throws for a library that cannot be loaded: the refusal is in the result.
[[nodiscard]] LoadResult load(Instance& instance, const std::filesystem::path& library,
                              Manifest permissions = {});

} // namespace phalanx::module_manager

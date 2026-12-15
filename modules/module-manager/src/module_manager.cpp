#include "phalanx/module_manager.hpp"

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "library.hpp"
#include "phalanx/c/host.hpp"
#include "phalanx/c/phalanx.h"

namespace phalanx::module_manager {

namespace {

using detail::Library;

/// A manifest observer wrapped so that it keeps its library loaded until the framework
/// releases it.
struct PinnedObserver {
    std::shared_ptr<Library> library;
    phalanx_observer_fn call;
    void* user_data;
    phalanx_release_fn release;
};

void pinned_call(void* user_data, phalanx_command command) {
    const auto* pinned = static_cast<const PinnedObserver*>(user_data);
    pinned->call(pinned->user_data, command);
}

void pinned_release(void* user_data) {
    auto* pinned = static_cast<PinnedObserver*>(user_data);
    if (pinned->release != nullptr) {
        pinned->release(pinned->user_data);
    }
    // Drops this observer's reference last, so the library outlives its own release function.
    delete pinned;
}

/// Thrown from the start hook when a declared observer cannot be registered.
struct ManifestError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

LoadResult refuse(LoadRefusal refusal, std::string reason) {
    return {.module = std::nullopt, .refusal = refusal, .reason = std::move(reason)};
}

bool well_formed(phalanx_string text) {
    return text.data != nullptr || text.size == 0;
}

std::string_view view(phalanx_string text) {
    return text.size == 0 ? std::string_view{} : std::string_view{text.data, text.size};
}

/// Registers the manifest's observers through the C boundary, as the library would itself.
void register_observers(Module& module, const phalanx_manifest& manifest,
                        const std::shared_ptr<Library>& library) {
    const BoundaryHandle handle = open_boundary(module, manifest.boundary_version);
    const std::unique_ptr<phalanx_module, void (*)(phalanx_module*)> owned{
        handle.module, handle.api->release_module};
    if (manifest.connect != nullptr) {
        manifest.connect(handle.api);
    }
    for (std::size_t i = 0; i < manifest.observer_count; ++i) {
        phalanx_observer observer = manifest.observers[i];
        if (observer.call == nullptr) {
            throw ManifestError("observer " + std::to_string(i) + " has no function");
        }
        auto pinned = std::make_unique<PinnedObserver>(
            PinnedObserver{library, observer.call, observer.user_data, observer.release});
        observer.call = pinned_call;
        observer.user_data = pinned.get();
        observer.release = pinned_release;
        if (handle.api->observe(handle.module, &observer, nullptr) != PHALANX_OK) {
            // Not registered, so the framework never releases it: the unique_ptr does.
            throw ManifestError("observer " + std::to_string(i) +
                                " was refused: " + std::string{view(handle.api->last_error())});
        }
        static_cast<void>(pinned.release());
    }
}

} // namespace

LoadResult load(Instance& instance, const std::filesystem::path& library_path,
                Manifest permissions) {
    std::string error;
    const std::shared_ptr<Library> library = Library::open(library_path, error);
    if (!library) {
        return refuse(LoadRefusal::LibraryUnavailable,
                      "could not open '" + library_path.string() + "': " + error);
    }

    const auto manifest_of =
        reinterpret_cast<phalanx_manifest_fn>(library->function(PHALANX_MANIFEST_SYMBOL));
    if (manifest_of == nullptr) {
        return refuse(LoadRefusal::NoManifest,
                      "'" + library_path.string() + "' exports no " PHALANX_MANIFEST_SYMBOL);
    }
    const phalanx_manifest* manifest = manifest_of();
    if (manifest == nullptr) {
        return refuse(LoadRefusal::NoManifest,
                      "'" + library_path.string() + "' returned no manifest");
    }

    // Only boundary_version is read until the version is known to be supported.
    if (!boundary_supported(manifest->boundary_version)) {
        return refuse(LoadRefusal::UnsupportedBoundary,
                      "'" + library_path.string() + "' was built for boundary version " +
                          std::to_string(manifest->boundary_version) +
                          ", which this framework does not support (it supports " +
                          std::to_string(PHALANX_BOUNDARY_VERSION) + ")");
    }

    if (!well_formed(manifest->name) || manifest->name.size == 0 ||
        !well_formed(manifest->version) ||
        (manifest->observers == nullptr && manifest->observer_count != 0)) {
        return refuse(LoadRefusal::InvalidManifest,
                      "'" + library_path.string() +
                          "' has a malformed manifest: it needs a name, and views with data");
    }
    const std::string name{view(manifest->name)};

    ModuleDefinition definition{
        .name = name,
        .version = std::string{view(manifest->version)},
        .manifest = permissions,
        .start = [manifest,
                  &library](Module& module) { register_observers(module, *manifest, library); },
    };

    try {
        LoadResult result;
        result.module = instance.start_module(std::move(definition));
        return result;
    } catch (const ManifestError& failure) {
        return refuse(LoadRefusal::InvalidManifest, "module '" + name + "' from '" +
                                                        library_path.string() +
                                                        "': " + failure.what());
    } catch (const std::invalid_argument& failure) {
        return refuse(LoadRefusal::NameTaken, failure.what());
    }
}

} // namespace phalanx::module_manager

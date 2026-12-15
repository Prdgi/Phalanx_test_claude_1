#pragma once

#include <cstdint>
#include <utility>

#include "phalanx/c/phalanx.h"
#include "phalanx/c/wrapper.hpp"
#include "phalanx/instance.hpp"

namespace phalanx {

/// Whether this framework build supports modules built for `boundary_version`.
[[nodiscard]] bool boundary_supported(std::uint32_t boundary_version) noexcept;

/// The C boundary opened for one module: the framework's function table and a new handle on
/// the module, which the receiver releases with `api->release_module`.
struct BoundaryHandle {
    const phalanx_api* api = nullptr;
    phalanx_module* module = nullptr;
};

/// Opens the C boundary for `module`, which was built for `boundary_version`.
///
/// Throws std::invalid_argument if this framework does not support that boundary version.
[[nodiscard]] BoundaryHandle open_boundary(Module module, std::uint32_t boundary_version);

/// Wraps `module` for code written against the C++ wrapper, declaring the boundary version the
/// wrapper's header was built for. Compiled-in modules use it to run through the same boundary
/// as loaded ones.
///
/// Throws std::invalid_argument if this framework does not support that boundary version.
[[nodiscard]] inline boundary::Module wrap(Module module) {
    const BoundaryHandle handle = open_boundary(std::move(module), PHALANX_BOUNDARY_VERSION);
    return boundary::Module{handle.api, handle.module};
}

} // namespace phalanx

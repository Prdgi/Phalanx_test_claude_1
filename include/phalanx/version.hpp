#pragma once

#include <string_view>

namespace phalanx {

/// Returns the framework version as "major.minor.patch".
std::string_view version() noexcept;

}  // namespace phalanx

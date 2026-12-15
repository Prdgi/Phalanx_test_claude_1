#include "phalanx/version.hpp"

namespace phalanx {

std::string_view version() noexcept {
    return PHALANX_VERSION;
}

}  // namespace phalanx

#pragma once

#include <string_view>

namespace phalanx::detail {

/// True if an observer on `observed` receives a command on `path`: the same path, or one in its
/// subtree, compared by whole literal segments.
inline bool in_subtree(std::string_view observed, std::string_view path) {
    if (observed == "/") {
        return true;
    }
    if (!path.starts_with(observed)) {
        return false;
    }
    return path.size() == observed.size() || path[observed.size()] == '/';
}

} // namespace phalanx::detail

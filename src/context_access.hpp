#pragma once

#include <string_view>
#include <utility>

#include "phalanx/command.hpp"

namespace phalanx::detail {

/// The framework's own access to a context: creating it, choosing who writes, and recording
/// failure marks. Not part of the public API.
struct ContextAccess {
    [[nodiscard]] static Context create() { return Context{}; }

    /// Scopes every following write to `module` until the next call.
    static void set_writer(Context& context, std::string_view module) noexcept {
        context.writer_ = module;
    }

    static void add_failure(Context& context, FailureMark mark) {
        context.failures_.push_back(std::move(mark));
    }
};

} // namespace phalanx::detail

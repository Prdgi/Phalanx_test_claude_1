#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "phalanx/command.hpp"

namespace phalanx::detail {

/// The framework's own access to a context: creating it, choosing who writes, and recording
/// failure marks. Not part of the public API.
struct ContextAccess {
    /// A new, empty context for a command at follow-on `depth`, whose original command's
    /// context is `original` (null for a submitted command).
    [[nodiscard]] static std::shared_ptr<Context>
    create(std::size_t depth = 0, std::shared_ptr<const Context> original = {}) {
        std::shared_ptr<Context> context{new Context{}};
        context->depth_ = depth;
        context->original_ = std::move(original);
        return context;
    }

    /// Removes and returns the follow-ons attached so far, in attach order.
    [[nodiscard]] static std::vector<Context::FollowOn> take_follow_ons(Context& context) {
        return std::exchange(context.follow_ons_, {});
    }

    /// Scopes every following write to `module` until the next call.
    static void set_writer(Context& context, std::string_view module) noexcept {
        context.writer_ = module;
    }

    /// Removes and returns the reasons the running observer passed to mark_failure.
    [[nodiscard]] static std::vector<std::string> take_marked(Context& context) {
        return std::exchange(context.marked_, {});
    }

    static void add_failure(Context& context, FailureMark mark) {
        context.failures_.push_back(std::move(mark));
    }
};

} // namespace phalanx::detail

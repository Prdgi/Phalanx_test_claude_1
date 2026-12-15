#pragma once

// The C++ wrapper over the C boundary, header-only, for every module written in C++: compiled
// in or loaded from a library. It calls only the function table in phalanx/c/phalanx.h, so a
// module built with it needs nothing from the framework's binary.
//
// Its types mirror the framework's own: a Command with a path, payload, metadata and context,
// a Context that reads, writes, attaches follow-ons and marks failure, and a Module that
// registers observers and submits. Module code written against those names runs unchanged on
// either. Exceptions never cross the boundary: a call that fails throws here, as the
// framework's own API would, and an exception an observer lets escape becomes a failure mark.

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "phalanx/c/phalanx.h"
#include "phalanx/command.hpp"
#include "phalanx/instance.hpp"

namespace phalanx {

namespace boundary {

namespace detail {

inline phalanx_string to_c(std::string_view text) noexcept {
    return {text.data(), text.size()};
}

inline phalanx_bytes to_c(std::span<const std::byte> bytes) noexcept {
    return {bytes.data(), bytes.size()};
}

inline std::string_view from_c(phalanx_string text) noexcept {
    return text.size == 0 ? std::string_view{} : std::string_view{text.data, text.size};
}

inline std::span<const std::byte> from_c(phalanx_bytes bytes) noexcept {
    return bytes.size == 0
               ? std::span<const std::byte>{}
               : std::span<const std::byte>{static_cast<const std::byte*>(bytes.data), bytes.size};
}

inline std::span<const std::byte> bytes_of(std::string_view text) noexcept {
    return std::as_bytes(std::span{text.data(), text.size()});
}

/// Throws, for a failed call, the exception the framework's own API throws for that failure.
inline void check(const phalanx_api& api, phalanx_status status) {
    if (status == PHALANX_OK) {
        return;
    }
    const std::string message{from_c(api.last_error())};
    switch (status) {
    case PHALANX_INVALID_ARGUMENT:
        throw std::invalid_argument(message);
    case PHALANX_LIMIT_REACHED:
        throw std::length_error(message);
    case PHALANX_MODULE_STOPPED:
        throw std::logic_error(message);
    default:
        throw std::runtime_error(message);
    }
}

} // namespace detail

/// A command's context, reached through the boundary. See phalanx::Context; the same calls
/// behave the same way here. Valid only during the observer's call.
class Context {
public:
    Context(const phalanx_api& api, phalanx_command command,
            phalanx_scope scope = PHALANX_SCOPE_COMMAND)
        : api_(&api), command_(command), scope_(scope) {}

    void write(std::string_view name, std::span<const std::byte> value) {
        detail::check(*api_, api_->write_entry(command_, detail::to_c(name), detail::to_c(value)));
    }

    void write(std::string_view name, std::string_view text) {
        write(name, detail::bytes_of(text));
    }

    [[nodiscard]] std::optional<std::span<const std::byte>> read(std::string_view module,
                                                                 std::string_view name) const {
        phalanx_bytes value{};
        const phalanx_status status =
            api_->read_entry(command_, scope_, detail::to_c(module), detail::to_c(name), &value);
        if (status == PHALANX_NOT_FOUND) {
            return std::nullopt;
        }
        detail::check(*api_, status);
        return detail::from_c(value);
    }

    /// Copies of the failure marks recorded so far, oldest first.
    [[nodiscard]] std::vector<FailureMark> failures() const {
        std::size_t count = 0;
        detail::check(*api_, api_->failure_count(command_, scope_, &count));
        std::vector<FailureMark> marks;
        marks.reserve(count);
        for (std::size_t i = 0; i < count; ++i) {
            phalanx_failure mark{};
            detail::check(*api_, api_->failure_at(command_, scope_, i, &mark));
            marks.push_back({std::string{detail::from_c(mark.module)},
                             static_cast<Stage>(mark.stage), std::string{detail::from_c(mark.path)},
                             std::string{detail::from_c(mark.reason)}});
        }
        return marks;
    }

    void attach_follow_on(std::string_view path, std::span<const std::byte> payload) {
        detail::check(*api_,
                      api_->attach_follow_on(command_, detail::to_c(path), detail::to_c(payload)));
    }

    void attach_follow_on(std::string_view path, std::string_view text) {
        attach_follow_on(path, detail::bytes_of(text));
    }

    void mark_failure(std::string_view reason) {
        detail::check(*api_, api_->mark_failure(command_, detail::to_c(reason)));
    }

    /// A read-only view of the original command's context if this command is a follow-on, or
    /// null. Valid only during the observer's call.
    [[nodiscard]] const Context* original() const {
        if (scope_ != PHALANX_SCOPE_COMMAND) {
            return nullptr;
        }
        if (!original_) {
            std::size_t count = 0;
            const phalanx_status status =
                api_->failure_count(command_, PHALANX_SCOPE_ORIGINAL, &count);
            if (status == PHALANX_NOT_FOUND) {
                return nullptr;
            }
            detail::check(*api_, status);
            original_ = std::make_unique<Context>(*api_, command_, PHALANX_SCOPE_ORIGINAL);
        }
        return original_.get();
    }

private:
    const phalanx_api* api_;
    phalanx_command command_;
    phalanx_scope scope_;
    mutable std::unique_ptr<Context> original_;
};

/// A command as an observer sees it through the boundary. See phalanx::Command. Every view
/// is valid only during the observer's call.
struct Command {
    std::string_view path;
    std::span<const std::byte> payload;
    const Metadata& metadata;
    Context& context;
};

/// A handler registered through the boundary.
using Observer = std::function<void(const Command&)>;

/// An observer declared as plain data. See phalanx::ObserverDeclaration.
struct ObserverDeclaration {
    Stage stage = Stage::Handle;
    std::string path{};
    Observer observer{};
    ObserverOrder order{};
};

/// A module's handle reached through the boundary. See phalanx::Module. Copies share one
/// boundary handle, released when the last copy goes.
class Module {
public:
    /// Takes ownership of `module`, opened on `api`. Throws std::invalid_argument if the table
    /// is not for the boundary version this header describes.
    Module(const phalanx_api* api, phalanx_module* module) : api_(api) {
        if (api == nullptr || module == nullptr) {
            throw std::invalid_argument("the boundary table and module handle must be set");
        }
        handle_ = {module, [api](phalanx_module* owned) { api->release_module(owned); }};
        if (api->boundary_version != PHALANX_BOUNDARY_VERSION) {
            throw std::invalid_argument("the framework's table is for boundary version " +
                                        std::to_string(api->boundary_version) + ", not " +
                                        std::to_string(PHALANX_BOUNDARY_VERSION));
        }
    }

    [[nodiscard]] std::string_view name() const noexcept {
        return detail::from_c(api_->module_name(handle_.get()));
    }

    [[nodiscard]] std::string_view version() const noexcept {
        return detail::from_c(api_->module_version(handle_.get()));
    }

    /// Registers an observer. Returns the id unobserve() takes.
    ObserverId observe(Stage stage, std::string path, Observer observer, ObserverOrder order = {}) {
        std::vector<phalanx_string> before;
        std::vector<phalanx_string> after;
        for (const auto& name : order.run_before) {
            before.push_back(detail::to_c(name));
        }
        for (const auto& name : order.run_after) {
            after.push_back(detail::to_c(name));
        }
        auto state = std::make_unique<State>(State{api_, std::move(observer)});
        const phalanx_observer declaration{static_cast<phalanx_stage>(stage),
                                           detail::to_c(path),
                                           &Module::call,
                                           state.get(),
                                           &Module::release,
                                           before.data(),
                                           before.size(),
                                           after.data(),
                                           after.size()};
        std::uint64_t id = 0;
        detail::check(*api_, api_->observe(handle_.get(), &declaration, &id));
        // The framework owns it now and releases it through Module::release.
        static_cast<void>(state.release());
        return ObserverId{id};
    }

    ObserverId observe(ObserverDeclaration declaration) {
        return observe(declaration.stage, std::move(declaration.path),
                       std::move(declaration.observer), std::move(declaration.order));
    }

    /// Unregisters this module's observer `id`. Returns false if it has none by that id.
    bool unobserve(ObserverId id) {
        const phalanx_status status = api_->unobserve(handle_.get(), id.value);
        if (status == PHALANX_NOT_FOUND) {
            return false;
        }
        detail::check(*api_, status);
        return true;
    }

    /// Submits a command and returns at once. See phalanx::Module::submit.
    Submission submit(std::string_view path, std::span<const std::byte> payload,
                      Priority priority = Priority::Normal, std::string_view serial_key = {}) {
        phalanx_submission out{};
        detail::check(*api_, api_->submit(handle_.get(), detail::to_c(path), detail::to_c(payload),
                                          static_cast<phalanx_priority>(priority),
                                          detail::to_c(serial_key), &out));
        return {out.accepted != 0 ? SubmitOutcome::Accepted : SubmitOutcome::Refused,
                CommandId{out.id}, static_cast<RefusalReason>(out.reason)};
    }

private:
    struct State {
        const phalanx_api* api;
        Observer observer;
    };

    /// Runs a C++ observer behind the C boundary. Nothing it throws crosses back: an escaped
    /// exception becomes a failure mark, as it would on the framework's own API.
    static void call(void* user_data, phalanx_command handle) noexcept {
        const auto& state = *static_cast<const State*>(user_data);
        const phalanx_api& api = *state.api;
        try {
            phalanx_string path{};
            phalanx_bytes payload{};
            phalanx_metadata raw{};
            detail::check(api, api.path(handle, &path));
            detail::check(api, api.payload(handle, &payload));
            detail::check(api, api.metadata(handle, &raw));
            const Metadata metadata{CommandId{raw.id},
                                    detail::from_c(raw.submitter),
                                    static_cast<Priority>(raw.requested_priority),
                                    static_cast<Priority>(raw.priority),
                                    detail::from_c(raw.serial_key),
                                    raw.is_follow_on != 0
                                        ? std::optional<CommandId>{CommandId{raw.follows}}
                                        : std::nullopt,
                                    static_cast<std::size_t>(raw.follow_on_depth)};
            Context context{api, handle};
            const Command command{detail::from_c(path), detail::from_c(payload), metadata, context};
            state.observer(command);
        } catch (const std::exception& error) {
            api.mark_failure(handle, detail::to_c(error.what()));
        } catch (...) {
            api.mark_failure(handle, detail::to_c("observer threw an exception that is not a "
                                                  "std::exception"));
        }
    }

    static void release(void* user_data) noexcept { delete static_cast<State*>(user_data); }

    const phalanx_api* api_;
    std::shared_ptr<phalanx_module> handle_;
};

} // namespace boundary
} // namespace phalanx

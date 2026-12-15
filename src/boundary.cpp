// The framework's side of the C boundary: the function table modules call, translating each C
// call into the C++ API and every exception into a status. No exception crosses the boundary.

#include <atomic>
#include <cstdint>
#include <cstring>
#include <exception>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "phalanx/c/host.hpp"

// The handle a module holds: a framework-owned copy of its C++ handle.
struct phalanx_module {
    phalanx::Module module;
};

namespace phalanx {

namespace {

// The C constants must name the same values as the C++ enums they are cast to and from.
static_assert(PHALANX_STAGE_GATE == static_cast<int>(Stage::Gate));
static_assert(PHALANX_STAGE_CONCLUDE == static_cast<int>(Stage::Conclude));
static_assert(PHALANX_PRIORITY_VERY_LOW == static_cast<int>(Priority::VeryLow));
static_assert(PHALANX_PRIORITY_NORMAL == static_cast<int>(Priority::Normal));
static_assert(PHALANX_PRIORITY_IMMEDIATE == static_cast<int>(Priority::Immediate));
static_assert(PHALANX_REFUSAL_STOPPING == static_cast<int>(RefusalReason::Stopping));
static_assert(PHALANX_REFUSAL_RESERVED_PATH == static_cast<int>(RefusalReason::ReservedPath));
static_assert(PHALANX_REFUSAL_QUEUE_FULL == static_cast<int>(RefusalReason::QueueFull));
static_assert(PHALANX_REFUSAL_MODULE_STOPPED == static_cast<int>(RefusalReason::ModuleStopped));

/// The observer call running on this thread, if any: the only command a handle reaches.
struct ActiveCall {
    std::uint64_t token = 0;
    const Command* command = nullptr;
};

thread_local ActiveCall active_call;
thread_local std::string last_error_message;
std::atomic<std::uint64_t> last_token{0};

/// Thrown inside this file for a status that no standard exception maps to.
struct StatusError : std::runtime_error {
    StatusError(phalanx_status status_, const std::string& message)
        : std::runtime_error(message), status(status_) {}
    phalanx_status status;
};

/// Runs `body`, returning PHALANX_OK, or the status for what it threw with its message kept
/// for last_error.
template <typename Body> phalanx_status guarded(Body&& body) noexcept {
    try {
        body();
        return PHALANX_OK;
    } catch (const StatusError& error) {
        last_error_message = error.what();
        return error.status;
    } catch (const std::invalid_argument& error) {
        last_error_message = error.what();
        return PHALANX_INVALID_ARGUMENT;
    } catch (const std::length_error& error) {
        last_error_message = error.what();
        return PHALANX_LIMIT_REACHED;
    } catch (const std::logic_error& error) {
        last_error_message = error.what();
        return PHALANX_MODULE_STOPPED;
    } catch (const std::exception& error) {
        last_error_message = error.what();
        return PHALANX_FAILED;
    } catch (...) {
        last_error_message = "unknown error";
        return PHALANX_FAILED;
    }
}

std::string_view view(phalanx_string text) {
    if (text.data == nullptr && text.size != 0) {
        throw std::invalid_argument("a string view has no data but a nonzero size");
    }
    return {text.data, text.size};
}

std::span<const std::byte> view(phalanx_bytes bytes) {
    if (bytes.data == nullptr && bytes.size != 0) {
        throw std::invalid_argument("a byte view has no data but a nonzero size");
    }
    return {static_cast<const std::byte*>(bytes.data), bytes.size};
}

phalanx_string to_c(std::string_view text) noexcept {
    return {text.data(), text.size()};
}

phalanx_bytes to_c(std::span<const std::byte> bytes) noexcept {
    return {bytes.data(), bytes.size()};
}

template <typename T> void require_out(T* out) {
    if (out == nullptr) {
        throw std::invalid_argument("an output pointer is null");
    }
}

/// The command a handle names, if its observer call is still running on this thread.
const Command& command_of(phalanx_command handle) {
    if (handle.token == 0 || handle.token != active_call.token) {
        throw StatusError(PHALANX_EXPIRED,
                          "the command handle has expired: handles and views are valid only "
                          "during the observer's call");
    }
    return *active_call.command;
}

/// The context a scope names: the command's own, or a follow-on's copy of its original's.
const Context& scoped(const Command& command, phalanx_scope scope) {
    if (scope == PHALANX_SCOPE_COMMAND) {
        return command.context;
    }
    if (scope == PHALANX_SCOPE_ORIGINAL) {
        if (const Context* original = command.context.original()) {
            return *original;
        }
        throw StatusError(PHALANX_NOT_FOUND, "the command is not a follow-on");
    }
    throw std::invalid_argument("unknown context scope " + std::to_string(scope));
}

Module& module_of(phalanx_module* module) {
    if (module == nullptr) {
        throw std::invalid_argument("the module handle is null");
    }
    return module->module;
}

template <typename Enum> Enum checked(std::int32_t value, Enum last, const char* what) {
    if (value < 0 || value > static_cast<std::int32_t>(last)) {
        throw std::invalid_argument(std::string{"unknown "} + what + " " + std::to_string(value));
    }
    return static_cast<Enum>(value);
}

/// A C observer, released once no copy of the C++ observer wrapping it remains.
struct ForeignObserver {
    phalanx_observer_fn call;
    void* user_data;
    phalanx_release_fn release;

    ForeignObserver(phalanx_observer_fn call_, void* user_data_, phalanx_release_fn release_)
        : call(call_), user_data(user_data_), release(release_) {}
    ForeignObserver(const ForeignObserver&) = delete;
    ForeignObserver& operator=(const ForeignObserver&) = delete;
    ForeignObserver(ForeignObserver&&) = delete;
    ForeignObserver& operator=(ForeignObserver&&) = delete;
    ~ForeignObserver() {
        if (release != nullptr) {
            release(user_data);
        }
    }

    /// Calls the C observer with a handle valid only until it returns.
    void operator()(const Command& command) const {
        const ActiveCall outer = active_call;
        active_call = {++last_token, &command};
        call(user_data, phalanx_command{active_call.token});
        active_call = outer;
    }
};

std::vector<std::string> names(const phalanx_string* list, std::size_t count) {
    if (list == nullptr && count != 0) {
        throw std::invalid_argument("an ordering list has no data but a nonzero count");
    }
    std::vector<std::string> result;
    result.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        result.emplace_back(view(list[i]));
    }
    return result;
}

// Module surface.

phalanx_string module_name(const phalanx_module* module) {
    return module == nullptr ? phalanx_string{nullptr, 0} : to_c(module->module.name());
}

phalanx_string module_version(const phalanx_module* module) {
    return module == nullptr ? phalanx_string{nullptr, 0} : to_c(module->module.version());
}

phalanx_status observe(phalanx_module* module, const phalanx_observer* observer,
                       std::uint64_t* id_out) {
    return guarded([&] {
        Module& target = module_of(module);
        require_out(observer);
        if (observer->call == nullptr) {
            throw std::invalid_argument("the observer has no function");
        }
        const Stage stage = checked(observer->stage, Stage::Conclude, "stage");
        std::string path{view(observer->path)};
        ObserverOrder order{names(observer->run_before, observer->run_before_count),
                            names(observer->run_after, observer->run_after_count)};
        auto foreign = std::make_shared<ForeignObserver>(observer->call, observer->user_data,
                                                         observer->release);
        ObserverId id;
        try {
            id = target.observe(
                stage, std::move(path), [foreign](const Command& command) { (*foreign)(command); },
                std::move(order));
        } catch (...) {
            // Nothing was registered, so user_data stays the caller's.
            foreign->release = nullptr;
            throw;
        }
        if (id_out != nullptr) {
            *id_out = id.value;
        }
    });
}

phalanx_status unobserve(phalanx_module* module, std::uint64_t id) {
    return guarded([&] {
        if (!module_of(module).unobserve(ObserverId{id})) {
            throw StatusError(PHALANX_NOT_FOUND,
                              "the module has no observer with id " + std::to_string(id));
        }
    });
}

phalanx_status submit(phalanx_module* module, phalanx_string path, phalanx_bytes payload,
                      phalanx_priority priority, phalanx_string serial_key,
                      phalanx_submission* out) {
    return guarded([&] {
        Module& target = module_of(module);
        require_out(out);
        const Submission submission =
            target.submit(view(path), view(payload),
                          checked(priority, Priority::Immediate, "priority"), view(serial_key));
        *out = {submission.accepted() ? 1 : 0, submission.id.value,
                static_cast<phalanx_refusal>(submission.reason)};
    });
}

void release_module(phalanx_module* module) {
    delete module;
}

// Command surface.

phalanx_status path(phalanx_command command, phalanx_string* out) {
    return guarded([&] {
        const Command& target = command_of(command);
        require_out(out);
        *out = to_c(target.path);
    });
}

phalanx_status payload(phalanx_command command, phalanx_bytes* out) {
    return guarded([&] {
        const Command& target = command_of(command);
        require_out(out);
        *out = to_c(target.payload);
    });
}

phalanx_status metadata(phalanx_command command, phalanx_metadata* out) {
    return guarded([&] {
        const Metadata& source = command_of(command).metadata;
        require_out(out);
        *out = {source.id.value,
                to_c(source.submitter),
                static_cast<phalanx_priority>(source.requested_priority),
                static_cast<phalanx_priority>(source.priority),
                to_c(source.serial_key),
                source.follows.has_value() ? 1 : 0,
                source.follows.value_or(CommandId{}).value,
                source.follow_on_depth};
    });
}

phalanx_status read_entry(phalanx_command command, phalanx_scope scope, phalanx_string module,
                          phalanx_string name, phalanx_bytes* out) {
    return guarded([&] {
        const Context& context = scoped(command_of(command), scope);
        require_out(out);
        const auto value = context.read(view(module), view(name));
        if (!value) {
            throw StatusError(PHALANX_NOT_FOUND, "no entry '" + std::string{view(name)} +
                                                     "' written by '" + std::string{view(module)} +
                                                     "'");
        }
        *out = to_c(*value);
    });
}

phalanx_status write_entry(phalanx_command command, phalanx_string name, phalanx_bytes value) {
    return guarded([&] { command_of(command).context.write(view(name), view(value)); });
}

phalanx_status failure_count(phalanx_command command, phalanx_scope scope, std::size_t* out) {
    return guarded([&] {
        const Context& context = scoped(command_of(command), scope);
        require_out(out);
        *out = context.failures().size();
    });
}

phalanx_status failure_at(phalanx_command command, phalanx_scope scope, std::size_t index,
                          phalanx_failure* out) {
    return guarded([&] {
        const auto failures = scoped(command_of(command), scope).failures();
        require_out(out);
        if (index >= failures.size()) {
            throw StatusError(PHALANX_NOT_FOUND,
                              "no failure mark at index " + std::to_string(index));
        }
        const FailureMark& mark = failures[index];
        *out = {to_c(mark.module), static_cast<phalanx_stage>(mark.stage), to_c(mark.path),
                to_c(mark.reason)};
    });
}

phalanx_status attach_follow_on(phalanx_command command, phalanx_string path,
                                phalanx_bytes payload) {
    return guarded(
        [&] { command_of(command).context.attach_follow_on(view(path), view(payload)); });
}

phalanx_status mark_failure(phalanx_command command, phalanx_string reason) {
    return guarded([&] { command_of(command).context.mark_failure(view(reason)); });
}

phalanx_string last_error() noexcept {
    return to_c(last_error_message);
}

constexpr phalanx_api api_v1{
    PHALANX_BOUNDARY_VERSION,
    module_name,
    module_version,
    observe,
    unobserve,
    submit,
    release_module,
    path,
    payload,
    metadata,
    read_entry,
    write_entry,
    failure_count,
    failure_at,
    attach_follow_on,
    mark_failure,
    last_error,
};

} // namespace

bool boundary_supported(std::uint32_t boundary_version) noexcept {
    return boundary_version == PHALANX_BOUNDARY_VERSION;
}

BoundaryHandle open_boundary(Module module, std::uint32_t boundary_version) {
    if (!boundary_supported(boundary_version)) {
        throw std::invalid_argument("module '" + std::string{module.name()} +
                                    "' was built for boundary version " +
                                    std::to_string(boundary_version) +
                                    ", which this framework does not support (it supports " +
                                    std::to_string(PHALANX_BOUNDARY_VERSION) + ")");
    }
    return {&api_v1, new phalanx_module{std::move(module)}};
}

} // namespace phalanx

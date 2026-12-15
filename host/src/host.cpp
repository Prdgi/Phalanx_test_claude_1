#include "phalanx/host.hpp"

#include <array>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "phalanx/module_manager.hpp"

namespace phalanx::host {

namespace detail {

struct HostState {
    explicit HostState(Instance& owner) : instance(&owner) {}

    Instance* instance;
    instance_manager::InstanceManager instances;
    std::optional<Module> module;

    std::mutex mutex;
    std::condition_variable carried_out;
    /// Reports of start commands carried out but not yet collected, by command id.
    std::map<std::uint64_t, StartReport> reports;
};

} // namespace detail

namespace {

constexpr std::string_view ceiling_flag = "--ceiling";

constexpr std::array level_names{
    std::pair{std::string_view{"very-low"}, Priority::VeryLow},
    std::pair{std::string_view{"low"}, Priority::Low},
    std::pair{std::string_view{"normal"}, Priority::Normal},
    std::pair{std::string_view{"high"}, Priority::High},
    std::pair{std::string_view{"very-high"}, Priority::VeryHigh},
    std::pair{std::string_view{"immediate"}, Priority::Immediate},
};

std::string_view trim(std::string_view text) {
    const auto first = text.find_first_not_of(" \t\r");
    if (first == std::string_view::npos) {
        return {};
    }
    const auto last = text.find_last_not_of(" \t\r");
    return text.substr(first, last - first + 1);
}

/// Splits off the first word of `text`, leaving the trimmed rest in `text`.
std::string_view next_word(std::string_view& text) {
    const auto end = text.find_first_of(" \t");
    const std::string_view word = text.substr(0, end);
    text = end == std::string_view::npos ? std::string_view{} : trim(text.substr(end));
    return word;
}

std::optional<Priority> level(std::string_view name) {
    for (const auto& [level_name, priority] : level_names) {
        if (level_name == name) {
            return priority;
        }
    }
    return std::nullopt;
}

/// Carries out one `load` directive, whose arguments are `arguments`. Returns a problem, or
/// nothing if the module started.
std::optional<std::string> load(Instance& instance, std::string_view arguments,
                                StartReport& report) {
    Manifest permissions{};
    if (arguments.starts_with(ceiling_flag)) {
        next_word(arguments);
        const std::string_view name = next_word(arguments);
        const auto ceiling = level(name);
        if (!ceiling) {
            return "unknown priority level '" + std::string{name} + "'";
        }
        permissions.priority_ceiling = *ceiling;
    }
    if (arguments.empty()) {
        return std::string{"load needs a library"};
    }
    module_manager::LoadResult result =
        module_manager::load(instance, std::filesystem::path{std::string{arguments}}, permissions);
    if (!result.loaded()) {
        return std::move(result.reason);
    }
    report.started.emplace_back(result.module->name());
    return std::nullopt;
}

/// Carries out a startup description in `instance`, marking each problem on `command`.
StartReport carry_out(Instance& instance, std::string_view description, const Command& command) {
    StartReport report;
    std::size_t number = 0;
    while (!description.empty()) {
        const auto end = description.find('\n');
        const std::string_view raw = description.substr(0, end);
        description =
            end == std::string_view::npos ? std::string_view{} : description.substr(end + 1);
        ++number;

        std::string_view line = trim(raw);
        if (line.empty() || line.front() == '#') {
            continue;
        }
        const std::string_view directive = next_word(line);
        std::optional<std::string> problem;
        if (directive == "load") {
            problem = load(instance, line, report);
        } else {
            problem = "unknown directive '" + std::string{directive} + "'";
        }
        if (problem) {
            std::string reported = "line " + std::to_string(number) + ": " + *problem;
            command.context.mark_failure(reported);
            report.problems.push_back(std::move(reported));
        }
    }
    return report;
}

std::string summary(const StartReport& report) {
    std::string text = "started " + std::to_string(report.started.size()) + " module(s)";
    for (const auto& name : report.started) {
        text += "\n" + name;
    }
    if (!report.problems.empty()) {
        text += "\n" + std::to_string(report.problems.size()) + " problem(s)";
    }
    return text;
}

} // namespace

Host::Host(Instance& instance) : state_(std::make_shared<detail::HostState>(instance)) {
    instance.start_module(state_->instances.definition());

    // The observer holds the state weakly, so a stopped host leaves no cycle behind.
    const std::weak_ptr<detail::HostState> weak = state_;
    ModuleDefinition definition{
        .name = std::string{module_name},
        .observers = {{
            .stage = Stage::Handle,
            .path = std::string{start_path},
            .observer =
                [weak](const Command& command) {
                    const auto state = weak.lock();
                    if (!state) {
                        return;
                    }
                    if (command.metadata.submitter != module_name) {
                        command.context.mark_failure(
                            "start commands are carried out only for the host");
                        return;
                    }
                    const std::string_view description{
                        reinterpret_cast<const char*>(command.payload.data()),
                        command.payload.size()};
                    StartReport report;
                    std::exception_ptr failure;
                    try {
                        report = carry_out(*state->instance, description, command);
                        command.context.write(result_entry, summary(report));
                    } catch (const std::exception& error) {
                        report.problems.emplace_back(error.what());
                        failure = std::current_exception();
                    }
                    {
                        const std::scoped_lock lock{state->mutex};
                        state->reports.insert_or_assign(command.metadata.id.value,
                                                        std::move(report));
                    }
                    state->carried_out.notify_all();
                    if (failure) {
                        std::rethrow_exception(failure);
                    }
                },
        }},
    };
    state_->module = instance.start_module(std::move(definition));
}

Host::~Host() = default;

StartReport Host::start(std::string_view description) {
    const Submission submission = state_->module->submit(
        start_path, std::as_bytes(std::span{description.data(), description.size()}));
    if (!submission.accepted()) {
        return {.started = {}, .problems = {"the start command was refused"}};
    }
    std::unique_lock lock{state_->mutex};
    state_->carried_out.wait(lock, [&] { return state_->reports.contains(submission.id.value); });
    auto found = state_->reports.find(submission.id.value);
    StartReport report = std::move(found->second);
    state_->reports.erase(found);
    return report;
}

Module& Host::module() noexcept {
    return *state_->module;
}

instance_manager::InstanceManager& Host::instances() noexcept {
    return state_->instances;
}

} // namespace phalanx::host

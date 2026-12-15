#include "phalanx/cli.hpp"

#include <array>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "phalanx/diagnostics.hpp"

namespace phalanx::cli {

namespace detail {

struct CliState {
    std::optional<Module> module;
    std::mutex mutex;
    std::condition_variable concluded;
    /// Outcomes of commands this module submitted, by id, until submit_line collects them.
    std::map<std::uint64_t, std::string> outcomes;
};

} // namespace detail

namespace {

constexpr std::array stage_names{std::string_view{"Gate"}, std::string_view{"Prepare"},
                                 std::string_view{"Handle"}, std::string_view{"Conclude"}};

constexpr std::array refusal_names{
    std::string_view{"the instance is stopping"}, std::string_view{"the path is reserved"},
    std::string_view{"the queue is full"}, std::string_view{"the module has stopped"}};

std::string_view text(std::span<const std::byte> bytes) {
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

std::string_view trim(std::string_view value) {
    const auto first = value.find_first_not_of(" \t\r");
    if (first == std::string_view::npos) {
        return {};
    }
    const auto last = value.find_last_not_of(" \t\r");
    return value.substr(first, last - first + 1);
}

/// Describes what became of a command, from its context at the start of Conclude.
std::string describe(const Command& command) {
    std::string outcome;
    const auto add = [&outcome](std::string line) {
        if (!outcome.empty()) {
            outcome += '\n';
        }
        outcome += line;
    };
    for (const std::string_view module : command.context.writers(result_entry)) {
        add(std::string{module} + ": " +
            std::string{text(*command.context.read(module, result_entry))});
    }
    for (const FailureMark& mark : command.context.failures()) {
        add("failed: " + mark.module + " (" +
            std::string{stage_names[static_cast<std::size_t>(mark.stage)]} + " " + mark.path +
            "): " + mark.reason);
    }
    if (outcome.empty()) {
        outcome = "no result";
    }
    return outcome;
}

} // namespace

Cli::Cli(Instance& instance, std::string name, Manifest manifest)
    : state_(std::make_shared<detail::CliState>()) {
    const std::weak_ptr<detail::CliState> weak = state_;
    const std::string own_name = name;
    ModuleDefinition definition{
        .name = std::move(name),
        .manifest = manifest,
        // On "/" in Conclude, so it runs once every result is written and before any
        // descendant's Conclude observer.
        .observers = {{
            .stage = Stage::Conclude,
            .path = "/",
            .observer =
                [weak, own_name](const Command& command) {
                    if (command.metadata.submitter != own_name ||
                        command.metadata.follows.has_value()) {
                        return;
                    }
                    const auto state = weak.lock();
                    if (!state) {
                        return;
                    }
                    std::string outcome = describe(command);
                    {
                        const std::scoped_lock lock{state->mutex};
                        state->outcomes.insert_or_assign(command.metadata.id.value,
                                                         std::move(outcome));
                    }
                    state->concluded.notify_all();
                },
        }},
    };
    state_->module = instance.start_module(std::move(definition));
}

Cli::~Cli() = default;

std::string Cli::submit_line(std::string_view line) {
    line = trim(line);
    if (line.empty()) {
        return {};
    }
    const auto split = line.find_first_of(" \t");
    const std::string_view path = line.substr(0, split);
    const std::string_view payload =
        split == std::string_view::npos ? std::string_view{} : trim(line.substr(split));

    const Submission submission =
        state_->module->submit(path, std::as_bytes(std::span{payload.data(), payload.size()}));
    if (!submission.accepted()) {
        return "refused: " +
               std::string{refusal_names[static_cast<std::size_t>(submission.reason)]};
    }
    std::unique_lock lock{state_->mutex};
    state_->concluded.wait(lock, [&] { return state_->outcomes.contains(submission.id.value); });
    auto found = state_->outcomes.find(submission.id.value);
    std::string outcome = std::move(found->second);
    state_->outcomes.erase(found);
    return outcome;
}

void Cli::run(std::istream& in, std::ostream& out) {
    std::string line;
    while (std::getline(in, line)) {
        if (trim(line) == quit_line) {
            return;
        }
        if (trim(line).empty()) {
            continue;
        }
        out << "> " << trim(line) << '\n' << submit_line(line) << '\n' << std::flush;
    }
}

} // namespace phalanx::cli

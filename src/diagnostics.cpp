#include "phalanx/diagnostics.hpp"

#include <array>
#include <charconv>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "diagnostics_payload.hpp"

// A diagnostic payload is UTF-8 text: one field per line, in a fixed order. A backslash or a
// line break inside a field is escaped as `\\` or `\n`, so no field can split a line.

namespace phalanx {

namespace {

constexpr std::array stage_names{std::string_view{"Gate"}, std::string_view{"Prepare"},
                                 std::string_view{"Handle"}, std::string_view{"Conclude"}};
constexpr std::array refusal_names{std::string_view{"Stopping"}, std::string_view{"ReservedPath"},
                                   std::string_view{"QueueFull"},
                                   std::string_view{"ModuleStopped"}};

class Writer {
public:
    void field(std::string_view value) {
        for (const char c : value) {
            if (c == '\\') {
                text_ += "\\\\";
            } else if (c == '\n') {
                text_ += "\\n";
            } else {
                text_ += c;
            }
        }
        text_ += '\n';
    }

    [[nodiscard]] std::vector<std::byte> bytes() const {
        const auto* first = reinterpret_cast<const std::byte*>(text_.data());
        return {first, first + text_.size()};
    }

private:
    std::string text_;
};

/// Splits a payload into its fields, or nothing if it is not well formed.
std::optional<std::vector<std::string>> fields_of(std::span<const std::byte> payload) {
    std::vector<std::string> fields;
    std::string current;
    bool escaped = false;
    for (const std::byte b : payload) {
        const auto c = static_cast<char>(b);
        if (escaped) {
            if (c == '\\') {
                current += '\\';
            } else if (c == 'n') {
                current += '\n';
            } else {
                return std::nullopt;
            }
            escaped = false;
        } else if (c == '\\') {
            escaped = true;
        } else if (c == '\n') {
            fields.push_back(std::move(current));
            current.clear();
        } else {
            current += c;
        }
    }
    if (escaped || !current.empty()) {
        return std::nullopt;
    }
    return fields;
}

template <typename Enum, std::size_t N>
std::optional<Enum> parse_name(const std::array<std::string_view, N>& names,
                               std::string_view text) {
    for (std::size_t i = 0; i < N; ++i) {
        if (names[i] == text) {
            return static_cast<Enum>(i);
        }
    }
    return std::nullopt;
}

/// The payload's fields if `command` is a diagnostic the framework emitted on `path`.
std::optional<std::vector<std::string>>
diagnostic_fields(const Command& command, std::string_view path, std::size_t count) {
    if (command.path != path || command.metadata.submitter != framework_submitter) {
        return std::nullopt;
    }
    auto fields = fields_of(command.payload);
    if (!fields || fields->size() != count) {
        return std::nullopt;
    }
    return fields;
}

} // namespace

namespace detail {

std::vector<std::byte> failure_payload(const FailureDiagnostic& diagnostic) {
    Writer writer;
    writer.field(std::to_string(diagnostic.command.value));
    writer.field(diagnostic.command_path);
    writer.field(diagnostic.mark.module);
    writer.field(stage_names[static_cast<std::size_t>(diagnostic.mark.stage)]);
    writer.field(diagnostic.mark.path);
    writer.field(diagnostic.mark.reason);
    return writer.bytes();
}

std::vector<std::byte> refusal_payload(const RefusalDiagnostic& diagnostic) {
    Writer writer;
    writer.field(diagnostic.module);
    writer.field(diagnostic.path);
    writer.field(refusal_names[static_cast<std::size_t>(diagnostic.reason)]);
    return writer.bytes();
}

std::vector<std::byte> module_payload(const ModuleDiagnostic& diagnostic) {
    Writer writer;
    writer.field(diagnostic.module);
    writer.field(diagnostic.version);
    writer.field(diagnostic.reload ? "reload" : "");
    return writer.bytes();
}

} // namespace detail

std::optional<FailureDiagnostic> read_failure_diagnostic(const Command& command) {
    auto fields = diagnostic_fields(command, failure_diagnostic_path, 6);
    if (!fields) {
        return std::nullopt;
    }
    const std::string& id_text = (*fields)[0];
    std::uint64_t id = 0;
    const auto [end, error] = std::from_chars(id_text.data(), id_text.data() + id_text.size(), id);
    const auto stage = parse_name<Stage>(stage_names, (*fields)[3]);
    if (error != std::errc{} || end != id_text.data() + id_text.size() || !stage) {
        return std::nullopt;
    }
    return FailureDiagnostic{CommandId{id}, std::move((*fields)[1]),
                             FailureMark{std::move((*fields)[2]), *stage, std::move((*fields)[4]),
                                         std::move((*fields)[5])}};
}

std::optional<RefusalDiagnostic> read_refusal_diagnostic(const Command& command) {
    auto fields = diagnostic_fields(command, refusal_diagnostic_path, 3);
    if (!fields) {
        return std::nullopt;
    }
    const auto reason = parse_name<RefusalReason>(refusal_names, (*fields)[2]);
    if (!reason) {
        return std::nullopt;
    }
    return RefusalDiagnostic{std::move((*fields)[0]), std::move((*fields)[1]), *reason};
}

std::optional<ModuleDiagnostic> read_module_diagnostic(const Command& command) {
    auto fields = diagnostic_fields(command, module_start_diagnostic_path, 3);
    if (!fields) {
        fields = diagnostic_fields(command, module_stop_diagnostic_path, 3);
    }
    if (!fields || ((*fields)[2] != "reload" && !(*fields)[2].empty())) {
        return std::nullopt;
    }
    return ModuleDiagnostic{std::move((*fields)[0]), std::move((*fields)[1]),
                            (*fields)[2] == "reload"};
}

} // namespace phalanx

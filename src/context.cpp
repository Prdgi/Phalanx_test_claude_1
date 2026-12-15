#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "path.hpp"
#include "phalanx/command.hpp"
#include "phalanx/diagnostics.hpp"

namespace phalanx {

void Context::write(std::string_view name, std::span<const std::byte> value) {
    if (name.empty()) {
        throw std::invalid_argument("a context entry needs a name");
    }
    for (auto& entry : entries_) {
        if (entry.module == writer_ && entry.name == name) {
            entry.value.assign(value.begin(), value.end());
            return;
        }
    }
    entries_.push_back({std::string{writer_}, std::string{name}, {value.begin(), value.end()}});
}

void Context::write(std::string_view name, std::string_view text) {
    write(name, std::as_bytes(std::span{text.data(), text.size()}));
}

void Context::attach_follow_on(std::string_view path, std::span<const std::byte> payload) {
    if (detail::in_subtree(diagnostics_prefix, path)) {
        throw std::invalid_argument("a follow-on cannot use the reserved path '" +
                                    std::string{path} + "'");
    }
    if (depth_ >= follow_on_depth_limit) {
        throw std::length_error("follow-on refused: the chain has reached the depth limit of " +
                                std::to_string(follow_on_depth_limit));
    }
    follow_ons_.push_back(
        {std::string{writer_}, std::string{path}, {payload.begin(), payload.end()}});
}

void Context::attach_follow_on(std::string_view path, std::string_view text) {
    attach_follow_on(path, std::as_bytes(std::span{text.data(), text.size()}));
}

void Context::mark_failure(std::string_view reason) {
    marked_.emplace_back(reason);
}

std::optional<std::span<const std::byte>> Context::read(std::string_view module,
                                                        std::string_view name) const {
    if (const Entry* entry = find(module, name)) {
        return std::span<const std::byte>{entry->value};
    }
    return std::nullopt;
}

std::vector<std::string_view> Context::writers(std::string_view name) const {
    std::vector<std::string_view> modules;
    for (const auto& entry : entries_) {
        if (entry.name == name) {
            modules.emplace_back(entry.module);
        }
    }
    return modules;
}

const Context::Entry* Context::find(std::string_view module, std::string_view name) const {
    for (const auto& entry : entries_) {
        if (entry.module == module && entry.name == name) {
            return &entry;
        }
    }
    return nullptr;
}

} // namespace phalanx

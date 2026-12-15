#include <stdexcept>

#include "phalanx/command.hpp"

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

std::optional<std::span<const std::byte>> Context::read(std::string_view module,
                                                        std::string_view name) const {
    if (const Entry* entry = find(module, name)) {
        return std::span<const std::byte>{entry->value};
    }
    return std::nullopt;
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

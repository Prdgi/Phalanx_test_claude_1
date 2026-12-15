#pragma once

#include <filesystem>
#include <memory>
#include <string>

namespace phalanx::module_manager::detail {

/// An open shared library, closed when the last reference to it goes. The only
/// platform-specific code in the module manager.
class Library {
public:
    /// Opens the library at `path`. Returns null and sets `error` if it cannot be opened.
    static std::shared_ptr<Library> open(const std::filesystem::path& path, std::string& error);

    ~Library();
    Library(const Library&) = delete;
    Library& operator=(const Library&) = delete;
    Library(Library&&) = delete;
    Library& operator=(Library&&) = delete;

    /// The address of the exported function `name`, or null if it has none.
    [[nodiscard]] void* function(const char* name) const;

private:
    explicit Library(void* handle) : handle_(handle) {}
    void* handle_;
};

} // namespace phalanx::module_manager::detail

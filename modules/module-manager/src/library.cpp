#include "library.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace phalanx::module_manager::detail {

#if defined(_WIN32)

namespace {
std::string last_error_text() {
    const DWORD code = GetLastError();
    char* buffer = nullptr;
    const DWORD size = FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, 0, reinterpret_cast<char*>(&buffer), 0, nullptr);
    std::string text = size != 0 && buffer != nullptr ? std::string{buffer, size}
                                                      : "error " + std::to_string(code);
    LocalFree(buffer);
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) {
        text.pop_back();
    }
    return text;
}
} // namespace

std::shared_ptr<Library> Library::open(const std::filesystem::path& path, std::string& error) {
    HMODULE handle = LoadLibraryW(path.c_str());
    if (handle == nullptr) {
        error = last_error_text();
        return nullptr;
    }
    return std::shared_ptr<Library>{new Library{handle}};
}

Library::~Library() {
    FreeLibrary(static_cast<HMODULE>(handle_));
}

void* Library::function(const char* name) const {
    return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(handle_), name));
}

#else

std::shared_ptr<Library> Library::open(const std::filesystem::path& path, std::string& error) {
    void* handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (handle == nullptr) {
        const char* text = dlerror();
        error = text != nullptr ? text : "unknown error";
        return nullptr;
    }
    return std::shared_ptr<Library>{new Library{handle}};
}

Library::~Library() {
    dlclose(handle_);
}

void* Library::function(const char* name) const {
    return dlsym(handle_, name);
}

#endif

} // namespace phalanx::module_manager::detail

#include "files.hpp"

#include <uv.h>

#include <algorithm>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace lucid::files {

std::string module_folder() {
#if defined(_WIN32)
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&module_folder), &self)) {
        return {};
    }
    std::wstring wide(32768, L'\0');
    const DWORD size = GetModuleFileNameW(self, wide.data(), static_cast<DWORD>(wide.size()));
    if (size == 0 || size >= wide.size()) return {};
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(size), nullptr, 0, nullptr, nullptr);
    std::string path(static_cast<std::size_t>(std::max(bytes, 0)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(size), path.data(), bytes, nullptr, nullptr);
    std::replace(path.begin(), path.end(), '\\', '/');
#else
    Dl_info info{};
    if (dladdr(reinterpret_cast<void *>(&module_folder), &info) == 0 || info.dli_fname == nullptr) return {};
    std::string path = info.dli_fname;
    if (path.empty() || path[0] != '/') {
        char folder[4096];
        std::size_t size = sizeof(folder);
        if (uv_cwd(folder, &size) != 0) return {};
        path = std::string(folder, size) + "/" + path;
    }
#endif
    const std::size_t slash = path.rfind('/');
    return slash == std::string::npos ? std::string() : path.substr(0, slash + 1);
}

}  // namespace lucid::files

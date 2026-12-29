#include "api.hpp"

#include <cstring>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <dlfcn.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>

#include <cstdint>
#else
#include <link.h>
#endif
#endif

namespace lucid::lua {

#define LUCID_DEFINE(result, name, arguments) result(*name) arguments = nullptr;
LUCID_LUA_API(LUCID_DEFINE)
#undef LUCID_DEFINE

namespace {

// Finds the library that is already loaded and never loads one: a second copy of Lua would crash later. The name differs
// between the server ( lua_shared_srv ), the client and the systems, so only its start is compared.
#if defined(_WIN32)

void *find_library() { return reinterpret_cast<void *>(GetModuleHandleA("lua_shared.dll")); }

void *find_symbol(void *library, const char *name) {
    return reinterpret_cast<void *>(GetProcAddress(static_cast<HMODULE>(library), name));
}

#else

bool is_lua_shared(const char *path) {
    if (path == nullptr) return false;
    const char *slash = std::strrchr(path, '/');
    return std::strncmp(slash == nullptr ? path : slash + 1, "lua_shared", 10) == 0;
}

void *open_loaded(const char *path) { return dlopen(path, RTLD_LAZY | RTLD_LOCAL | RTLD_NOLOAD); }

#if defined(__APPLE__)

void *find_library() {
    for (std::uint32_t i = 0; i < _dyld_image_count(); ++i) {
        const char *path = _dyld_get_image_name(i);
        if (is_lua_shared(path)) return open_loaded(path);
    }
    return nullptr;
}

#else

void *find_library() {
    std::string path;
    dl_iterate_phdr([](dl_phdr_info *info, std::size_t, void *data) {
        if (!is_lua_shared(info->dlpi_name)) return 0;
        *static_cast<std::string *>(data) = info->dlpi_name;
        return 1;
    }, &path);
    return path.empty() ? nullptr : open_loaded(path.c_str());
}

#endif

void *find_symbol(void *library, const char *name) { return dlsym(library, name); }

#endif

}  // namespace

std::string load() {
    if (lua_error != nullptr) return {};
    void *library = find_library();
    if (library == nullptr) return "lua_shared is not loaded";

    std::string missing;
#define LUCID_FIND(result, name, arguments)                                         \
    name = reinterpret_cast<result(*) arguments>(find_symbol(library, #name));      \
    if (name == nullptr) missing += std::string(missing.empty() ? "" : ", ") + #name;
    LUCID_LUA_API(LUCID_FIND)
#undef LUCID_FIND
    if (missing.empty()) return {};
    lua_error = nullptr;
    return "lua_shared has no " + missing;
}

namespace {

// ILuaShared::GetLuaInterface of LUASHARED003, a changed interface gets a new name. Read from the table of functions by hand:
// the compiler sees no class that implements an interface declared here, and may turn a virtual call of it into a jump to nowhere.
#if defined(_WIN32)
constexpr std::size_t kGetInterface = 6;  // one entry for the destructor
#else
constexpr std::size_t kGetInterface = 7;  // two entries for the destructor
#endif

void *get_interface(void *shared, unsigned char realm) {
    void **functions = nullptr;
    std::memcpy(&functions, shared, sizeof(functions));
    return reinterpret_cast<void *(*)(void *, unsigned char)>(functions[kGetInterface])(shared, realm);
}

}  // namespace

bool is_menu(lua_State *L) {
    // the engine is only asked if it can matter, so a change of it can't break a server
    lua_getfield(L, kGlobals, "MENU_DLL");
    const bool claimed = lua_toboolean(L, -1) != 0;
    lua_settop(L, -2);
    if (!claimed) return false;
    void *library = find_library();
    if (library == nullptr) return false;
    const auto create = reinterpret_cast<void *(*)(const char *, int *)>(find_symbol(library, "CreateInterface"));
    void *shared = create == nullptr ? nullptr : create("LUASHARED003", nullptr);
    void *menu = shared == nullptr ? nullptr : get_interface(shared, 2);
    if (menu == nullptr) return false;
    lua_State *state = nullptr;
    std::memcpy(&state, static_cast<const char *>(menu) + sizeof(void *), sizeof(state));  // behind the table of functions
    return state == L;
}

}  // namespace lucid::lua

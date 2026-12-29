#pragma once

#include "api.hpp"

#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <string_view>

namespace lucid::lua {

// Bad arguments. Bound functions throw it, so their C++ objects are gone before Lua jumps out of the call.
struct Fault : std::runtime_error {
    using std::runtime_error::runtime_error;
};

template <int (*Body)(lua_State *)>
int bound(lua_State *L) {
    char message[256];
    try {
        return Body(L);
    } catch (const std::exception &fault) {
        std::snprintf(message, sizeof(message), "%s", fault.what());
    }
    lua_pushlstring(L, message, std::char_traits<char>::length(message));
    return lua_error(L);
}

inline void push(lua_State *L, std::string_view text) { lua_pushlstring(L, text.data(), text.size()); }

inline std::string_view check_string(lua_State *L, int index, const char *name) {
    // no numbers: lua_tolstring would change the caller's value
    if (lua_type(L, index) != String) throw Fault(std::string(name) + " must be a string");
    std::size_t size = 0;
    const char *data = lua_tolstring(L, index, &size);
    return {data, size};
}

inline double check_number(lua_State *L, int index, const char *name) {
    if (lua_type(L, index) != Number) throw Fault(std::string(name) + " must be a number");
    return lua_tonumber(L, index);
}

inline double check_integer(lua_State *L, int index, const char *name, double low, double high) {
    const double value = check_number(L, index, name);
    if (!(value >= low && value <= high) || value != std::floor(value)) {
        throw Fault(std::string(name) + " must be an integer from " + std::to_string(static_cast<long long>(low)) + " to " +
                    std::to_string(static_cast<long long>(high)));
    }
    return value;
}

inline bool is_none(lua_State *L, int index) { return lua_type(L, index) <= Nil; }

// Functions get the pointer as their first upvalue.
template <typename T>
T &self(lua_State *L) {
    return *static_cast<T *>(lua_touserdata(L, upvalue(1)));
}

// Sets `name` of the table on top of the stack.
template <int (*Body)(lua_State *)>
void set_function(lua_State *L, const char *name, void *pointer) {
    lua_pushlightuserdata(L, pointer);
    lua_pushcclosure(L, bound<Body>, 1);
    lua_setfield(L, -2, name);
}

}  // namespace lucid::lua

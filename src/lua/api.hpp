#pragma once

#include <cstddef>
#include <string>

struct lua_State;
using lua_CFunction = int (*)(lua_State *);

// The Lua C API of the running game, looked up by name at runtime. This is all lucid needs from the game: no engine
// interfaces, so a game update can break it only by changing the Lua API itself.
namespace lucid::lua {

enum Type : int { None = -1, Nil = 0, Boolean = 1, LightUserdata = 2, Number = 3, String = 4, Table = 5, Function = 6 };

inline constexpr int kRegistry = -10000;
inline constexpr int kGlobals = -10002;
constexpr int upvalue(int index) { return kGlobals - index; }

#define LUCID_LUA_API(X)                                             \
    X(void, lua_settop, (lua_State *, int))                          \
    X(int, lua_gettop, (lua_State *))                                \
    X(void, lua_pushvalue, (lua_State *, int))                       \
    X(int, lua_checkstack, (lua_State *, int))                       \
    X(void, lua_pushnil, (lua_State *))                              \
    X(void, lua_pushboolean, (lua_State *, int))                     \
    X(void, lua_pushnumber, (lua_State *, double))                   \
    X(void, lua_pushlstring, (lua_State *, const char *, std::size_t)) \
    X(void, lua_pushlightuserdata, (lua_State *, void *))            \
    X(void, lua_pushcclosure, (lua_State *, lua_CFunction, int))     \
    X(void, lua_createtable, (lua_State *, int, int))                \
    X(void, lua_setfield, (lua_State *, int, const char *))          \
    X(void, lua_getfield, (lua_State *, int, const char *))          \
    X(int, lua_next, (lua_State *, int))                             \
    X(void, lua_rawset, (lua_State *, int))                          \
    X(void, lua_rawget, (lua_State *, int))                          \
    X(void, lua_rawseti, (lua_State *, int, int))                    \
    X(void, lua_rawgeti, (lua_State *, int, int))                    \
    X(std::size_t, lua_objlen, (lua_State *, int))                   \
    X(int, lua_type, (lua_State *, int))                             \
    X(int, lua_toboolean, (lua_State *, int))                        \
    X(double, lua_tonumber, (lua_State *, int))                      \
    X(const char *, lua_tolstring, (lua_State *, int, std::size_t *)) \
    X(void *, lua_touserdata, (lua_State *, int))                    \
    X(const void *, lua_topointer, (lua_State *, int))               \
    X(int, lua_error, (lua_State *))

#define LUCID_DECLARE(result, name, arguments) extern result(*name) arguments;
LUCID_LUA_API(LUCID_DECLARE)
#undef LUCID_DECLARE

// Empty if everything was found.
std::string load();
// Whether the engine itself says that this is the main menu. A global like MENU_DLL can be set by anybody.
bool is_menu(lua_State *L);

}  // namespace lucid::lua

#include "core/runtime.hpp"
#include "lua/bind.hpp"

#include <memory>
#include <mutex>
#include <unordered_map>

#if defined(_WIN32)
#define LUCID_EXPORT extern "C" __declspec(dllexport)
#else
#define LUCID_EXPORT extern "C" __attribute__((visibility("default")))
#endif

namespace lucid {

#if defined(LUCID_BENCH)
void push_bench(lua_State *L);
#endif

namespace {

using namespace lua;

// The protocol of the `lucid` table. Raise it when Dreamwork has to know about a change.
constexpr int kVersion = 1;

// Leaked on purpose: a thread that still runs when the process exits without gmod13_close must not meet a destroyed map.
auto &runtimes() {
    static auto *map = new std::unordered_map<const void *, std::unique_ptr<Runtime>>;
    return *map;
}

// The registry table is the same for all coroutines of a state, `require` can run in any of them.
const void *state_key(lua_State *L) { return lua_topointer(L, kRegistry); }

std::mutex &runtimes_mutex() {
    static auto *mutex = new std::mutex;
    return *mutex;
}

// type, id, ... or nothing
int poll(lua_State *L) {
    const auto event = self<Runtime>(L).poll();
    if (!event) return 0;

    const auto begin = [&](std::string_view type) {
        push(L, type);
        lua_pushnumber(L, event->id);
    };
    switch (event->type) {
    case Event::Type::Connect:
        begin("connect");
        push(L, event->data);
        lua_pushnumber(L, event->port);
        return 4;
    case Event::Type::Accept:
        begin("accept");
        lua_pushnumber(L, event->peer);
        push(L, event->data);
        lua_pushnumber(L, event->port);
        return 5;
    case Event::Type::Data:
        begin("data");
        push(L, event->data);
        return 3;
    case Event::Type::End:
        begin("end");
        return 2;
    case Event::Type::Close:
        begin("close");
        if (event->data.empty()) return 2;
        push(L, event->data);
        return 3;
    }
    return 0;
}

#if !defined(LUCID_CLIENT)

Id check_id(lua_State *L) { return static_cast<Id>(check_integer(L, 1, "id", 1, 4294967295.0)); }

int tcp_listen(lua_State *L) {
    ListenOptions options;
    options.host = check_string(L, 1, "host");
    options.port = static_cast<int>(check_integer(L, 2, "port", 0, 65535));
    if (!is_none(L, 3)) options.limit = static_cast<std::size_t>(check_integer(L, 3, "limit", 1, 65535));
    const ListenResult result = self<Runtime>(L).listen(std::move(options));
    if (result.id == 0) {
        lua_pushnil(L);
        push(L, result.error);
        return 2;
    }
    lua_pushnumber(L, result.id);
    lua_pushnumber(L, result.port);
    return 2;
}

int tcp_connect(lua_State *L) {
    std::string host(check_string(L, 1, "host"));
    const int port = static_cast<int>(check_integer(L, 2, "port", 1, 65535));
    const double timeout = is_none(L, 3) ? 30.0 : check_number(L, 3, "timeout");
    if (!(timeout > 0 && timeout <= 3600)) throw Fault("timeout must be from 0 to 3600 seconds");
    lua_pushnumber(L, self<Runtime>(L).connect(std::move(host), port, static_cast<std::uint64_t>(timeout * 1000) + 1));
    return 1;
}

int tcp_send(lua_State *L) {
    const Id id = check_id(L);
    lua_pushboolean(L, self<Runtime>(L).send(id, std::string(check_string(L, 2, "data"))));
    return 1;
}

int tcp_close(lua_State *L) {
    lua_pushboolean(L, self<Runtime>(L).close(check_id(L), false));
    return 1;
}

int tcp_abort(lua_State *L) {
    lua_pushboolean(L, self<Runtime>(L).close(check_id(L), true));
    return 1;
}

int tcp_unsent(lua_State *L) {
    const auto size = self<Runtime>(L).unsent(check_id(L));
    if (!size) return 0;
    lua_pushnumber(L, static_cast<double>(*size));
    return 1;
}

#endif

void push_library(lua_State *L, Runtime *runtime) {
    lua_createtable(L, 0, 4);
    lua_pushnumber(L, kVersion);
    lua_setfield(L, -2, "version");
    set_function<poll>(L, "poll", runtime);

#if !defined(LUCID_CLIENT)
    // Any server can run Lua on a client. Raw sockets there would open the player's home network to it, so the client
    // module is built without them: no setting and no Lua code can bring them back.
    lua_createtable(L, 0, 6);
    set_function<tcp_listen>(L, "listen", runtime);
    set_function<tcp_connect>(L, "connect", runtime);
    set_function<tcp_send>(L, "send", runtime);
    set_function<tcp_close>(L, "close", runtime);
    set_function<tcp_abort>(L, "abort", runtime);
    set_function<tcp_unsent>(L, "unsent", runtime);
    lua_setfield(L, -2, "tcp");
#endif

#if defined(LUCID_BENCH)
    push_bench(L);
    lua_setfield(L, -2, "bench");
#endif
}

int open(lua_State *L) {
    Runtime *pointer = nullptr;
    {
        std::lock_guard<std::mutex> lock(runtimes_mutex());
        // `require` runs this every time, functions of the first call still use the first runtime
        std::unique_ptr<Runtime> &slot = runtimes()[state_key(L)];
        if (slot == nullptr) {
            auto runtime = std::make_unique<Runtime>();
            if (!runtime->error().empty()) throw Fault("lucid: " + runtime->error());
            slot = std::move(runtime);
        }
        pointer = slot.get();
    }
    push_library(L, pointer);
    lua_setfield(L, kGlobals, "lucid");
    return 0;
}

}  // namespace
}  // namespace lucid

LUCID_EXPORT int gmod13_open(lua_State *L) {
    if (const std::string error = lucid::lua::load(); !error.empty()) {
        // without the API there is no way to raise an error, `lucid` just stays nil
        std::fprintf(stderr, "lucid: %s\n", error.c_str());
        return 0;
    }
    return lucid::lua::bound<lucid::open>(L);
}

LUCID_EXPORT int gmod13_close(lua_State *L) {
    std::unique_ptr<lucid::Runtime> runtime;
    {
        std::lock_guard<std::mutex> lock(lucid::runtimes_mutex());
        if (!lucid::lua::load().empty()) return 0;
        const auto found = lucid::runtimes().find(lucid::state_key(L));
        if (found == lucid::runtimes().end()) return 0;
        runtime = std::move(found->second);
        lucid::runtimes().erase(found);
    }
    return 0;
}

#include "core/checksum.hpp"
#include "core/net.hpp"
#include "core/runtime.hpp"
#include "core/server.hpp"
#include "core/system.hpp"
#include "lua/bind.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#include <memory>
#include <mutex>
#include <type_traits>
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
constexpr int kVersion = 14;

#if defined(LUCID_CLIENT)
// Any server that a player joins can run Lua. Real content stays far below this, a script that wants to fill the memory of
// the player does not. Only the launch option takes the limits away, nothing that Lua can do.
constexpr Limits kClientLimits{512u * 1024 * 1024, 1024u * 1024 * 1024, 64u * 1024 * 1024, 512u * 1024 * 1024, 120000, true, 256,
                                 4, 1024, 4096, 65536, 2u << 20, 512u * 1024 * 1024,
                                 4, 32768, 512u * 1024 * 1024};
#endif

// What the functions of one Lua state share.
struct State {
    Runtime runtime;
    checksum::Crc crc;
    std::vector<physics::State> states;  // only to keep its memory
};

// Leaked on purpose: a thread that still runs when the process exits without gmod13_close must not meet a destroyed map.
auto &runtimes() {
    static auto *map = new std::unordered_map<const void *, std::unique_ptr<State>>;
    return *map;
}

// The registry table is the same for all coroutines of a state, `require` can run in any of them.
const void *state_key(lua_State *L) { return lua_topointer(L, kRegistry); }

std::mutex &runtimes_mutex() {
    static auto *mutex = new std::mutex;
    return *mutex;
}

void push_records(lua_State *L, const std::vector<dns::Record> &records) {
    lua_createtable(L, static_cast<int>(records.size()), 0);
    for (std::size_t i = 0; i < records.size(); ++i) {
        const dns::Record &record = records[i];
        lua_createtable(L, 0, 4);
        push(L, record.name);
        lua_setfield(L, -2, "name");
        lua_pushnumber(L, record.type);
        lua_setfield(L, -2, "type");
        lua_pushnumber(L, record.ttl);
        lua_setfield(L, -2, "ttl");
        push(L, record.data);
        lua_setfield(L, -2, "data");
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
}

// The rest of a result event: addresses, or code, truncated, answers, authority.
int push_dns(lua_State *L, const dns::Reply &reply) {
    if (!reply.addresses.empty()) {
        lua_createtable(L, static_cast<int>(reply.addresses.size()), 0);
        for (std::size_t i = 0; i < reply.addresses.size(); ++i) {
            push(L, from_address(reply.addresses[i]).first);
            lua_rawseti(L, -2, static_cast<int>(i + 1));
        }
        return 3;
    }
    lua_pushnumber(L, reply.rcode);
    lua_pushboolean(L, reply.truncated);
    push_records(L, reply.answers);
    push_records(L, reply.authority);
    return 6;
}

// type, id, ... or nothing
int poll(lua_State *L) {
    const auto event = self<State>(L).runtime.poll();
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
    case Event::Type::Datagram:
        begin("datagram");
        push(L, event->data);
        push(L, event->address);
        lua_pushnumber(L, event->port);
        return 5;
    case Event::Type::Message:
        begin("message");
        push(L, event->data);
        lua_pushboolean(L, event->binary);
        return 4;
    case Event::Type::Change:
        begin("change");
        push(L, event->data);
        return 3;
    case Event::Type::End:
        begin("end");
        return 2;
    case Event::Type::Response:
        begin("response");
        lua_pushnumber(L, event->port);
        push(L, event->data);
        push(L, event->url);
        push(L, event->address);
        return 6;
    case Event::Type::Ready:
        begin("ready");
        push(L, event->data);
        return 3;
    case Event::Type::Result:
        begin("result");
        if (event->trace) {
            for (const float value : *event->trace) lua_pushnumber(L, value);
            return 2 + static_cast<int>(event->trace->size());
        }
        if (event->shape != nullptr) {
            lua_pushnumber(L, event->shape->volume());
            lua_pushnumber(L, event->shape->radius());
            return 4;
        }
        if (event->dns != nullptr) return push_dns(L, *event->dns);
        if (event->sound != nullptr) {
            lua_pushnumber(L, static_cast<double>(event->sound->frames()) / event->sound->rate);
            lua_pushnumber(L, event->sound->channels);
            lua_pushnumber(L, event->sound->rate);
            return 5;
        }
        if (event->status) {
            if (*event->status == crypto::kOk) push(L, event->data);
            else lua_pushnil(L);
            lua_pushnumber(L, *event->status);
            return 4;
        }
        if (event->failed) lua_pushnil(L);
        push(L, event->data);
        if (event->failed) return 4;
        if (event->messages) {
            push(L, *event->messages);
        } else {
            lua_pushnumber(L, static_cast<double>(event->consumed));
        }
        return 4;
    case Event::Type::Request: {
        const Incoming &request = *event->request;
        begin("request");
        lua_pushnumber(L, event->peer);
        push(L, request.method);
        push(L, request.target);
        push(L, request.headers);
        push(L, request.body);
        push(L, request.address);
        lua_pushnumber(L, request.port);
        push(L, request.local_address);
        lua_pushnumber(L, request.local_port);
        lua_pushboolean(L, request.socket);
        return 12;
    }
    case Event::Type::Close:
        begin("close");
        if (event->data.empty()) lua_pushnil(L);
        else push(L, event->data);
        if (event->port == 0) return 3;
        lua_pushnumber(L, event->port);
        push(L, event->url);
        return 5;
    }
    return 0;
}

// operation, data, extra?, option?, flags?, start?, limit?
codec::Job check_job(lua_State *L, const Limits &limits) {
    codec::Job job;
    const auto operation = codec::find_operation(check_string(L, 1, "operation"));
    if (!operation) throw Fault("unknown operation");
    job.operation = *operation;
    job.data = check_string(L, 2, "data");
    if (!is_none(L, 3)) job.extra = check_string(L, 3, "extra");
    if (!is_none(L, 4)) job.option = static_cast<std::uint32_t>(check_integer(L, 4, "option", 0, 4294967295.0));
    if (!is_none(L, 5)) job.flags = static_cast<std::uint32_t>(check_integer(L, 5, "flags", 0, 4294967295.0));
    if (!is_none(L, 6)) {
        // one behind the end is an empty rest
        const double start = check_number(L, 6, "start");
        if (!(start >= 1) || start != std::floor(start)) throw Fault("start must be a positive integer");
        job.data.remove_prefix(static_cast<std::size_t>(std::min(start - 1, static_cast<double>(job.data.size()))));
    }
    // strings of LuaJIT end at 2 GiB
    if (!is_none(L, 7)) job.limit = static_cast<std::size_t>(check_integer(L, 7, "limit", 0, 2147483000));
    job.limit = std::min(job.limit, limits.output);
    // the data stays the same, a smaller dictionary only finds less
    if (job.operation == codec::Operation::LzmaEncode) job.flags = std::min(job.flags, limits.dictionary);
    return job;
}

int compress_process(lua_State *L) {
    const codec::Result result = codec::process(check_job(L, self<State>(L).runtime.limits()));
    if (!result.error.empty()) {
        lua_pushnil(L);
        push(L, result.error);
        return 2;
    }
    push(L, result.output);
    lua_pushnumber(L, static_cast<double>(result.consumed));
    return 2;
}

// Nothing if there are too many jobs already.
int push_job(lua_State *L, Id id) {
    if (id == 0) return 0;
    lua_pushnumber(L, id);
    return 1;
}

int compress_run(lua_State *L) {
    Runtime &runtime = self<State>(L).runtime;
    const codec::Job job = check_job(L, runtime.limits());
    return push_job(L, runtime.run(job, job.data, job.extra));
}

// operation, input, numbers...
crypto::Job check_crypto(lua_State *L) {
    crypto::Job job;
    job.operation = crypto::find_operation(check_string(L, 1, "operation"));
    if (job.operation == nullptr) throw Fault("unknown operation");
    job.input = check_string(L, 2, "input");
    if (lua_gettop(L) != static_cast<int>(job.operation->count) + 2) throw Fault("wrong number of arguments for this operation");
    for (std::size_t i = 0; i < job.operation->count; ++i) {
        job.values[i] = static_cast<std::uint32_t>(check_integer(L, static_cast<int>(i) + 3, "number", 0, 4294967295.0));
    }
    return job;
}

// Output or nil, status.
int crypto_process(lua_State *L) {
    const crypto::Job job = check_crypto(L);
    if (job.operation->slow) throw Fault("this operation would stop the game, use `run`");
    const crypto::Result result = crypto::process(job);
    if (result.status == crypto::kOk) push(L, result.output);
    else lua_pushnil(L);
    lua_pushnumber(L, result.status);
    return 2;
}

int crypto_run(lua_State *L) { return push_job(L, self<State>(L).runtime.run_crypto(check_crypto(L))); }

// Lua has signed and unsigned ones.
std::uint32_t check_seed(lua_State *L) { return static_cast<std::uint32_t>(static_cast<std::int64_t>(check_integer(L, 1, "seed", -2147483648.0, 4294967295.0))); }

// seed, algorithm, size, octaves, frequency, lacunarity, persistence, x, y, z, width, height, depth, flat
int noise_fill(lua_State *L) {
    noise::Grid grid;
    grid.seed = check_seed(L);
    grid.algorithm = static_cast<std::uint32_t>(check_integer(L, 2, "algorithm", 0, 255.0));
    grid.size = static_cast<std::uint32_t>(check_integer(L, 3, "size", 0, 4294967295.0));
    grid.octaves = static_cast<std::int32_t>(check_integer(L, 4, "octaves", 0, 2147483647));
    double *const numbers[] = {&grid.frequency, &grid.lacunarity, &grid.persistence, &grid.x, &grid.y, &grid.z};
    for (int i = 0; i < 6; ++i) *numbers[i] = check_number(L, i + 5, "number");
    grid.width = static_cast<std::uint32_t>(check_integer(L, 11, "width", 0, 4294967295.0));
    grid.height = static_cast<std::uint32_t>(check_integer(L, 12, "height", 0, 4294967295.0));
    grid.depth = static_cast<std::uint32_t>(check_integer(L, 13, "depth", 0, 4294967295.0));
    grid.is_flat = check_integer(L, 14, "flat", 0, 1) != 0;
    return push_job(L, self<State>(L).runtime.run_noise(grid));
}

// seed, candidates, size, distance, left, bottom, right, top
int noise_scatter(lua_State *L) {
    noise::Points points;
    points.seed = check_seed(L);
    points.candidates = static_cast<std::int32_t>(check_integer(L, 2, "candidates", 0, 2147483647));
    double *const numbers[] = {&points.size, &points.distance, &points.left, &points.bottom, &points.right, &points.top};
    for (int i = 0; i < 6; ++i) *numbers[i] = check_number(L, i + 3, "number");
    return push_job(L, self<State>(L).runtime.run_noise(points));
}

// data, options
int image_convert(lua_State *L) {
    const auto data = check_string(L, 1, "data");
    return push_job(L, self<State>(L).runtime.run_image(data, check_string(L, 2, "options")));
}

// request
int shader_compile(lua_State *L) {
    return push_job(L, self<State>(L).runtime.run_shader(check_string(L, 1, "request")));
}

std::uint32_t check_uint32(lua_State *L, int index, const char *name) {
    return static_cast<std::uint32_t>(check_integer(L, index, name, 0, 4294967295.0));
}

// data, value
int checksum_adler32(lua_State *L) {
    lua_pushnumber(L, checksum::adler32(check_uint32(L, 2, "value"), check_string(L, 1, "data")));
    return 1;
}

// data, value, width, polynomial, reflected
int checksum_crc(lua_State *L) {
    const std::string_view data = check_string(L, 1, "data");
    // the bit library of Lua makes signed integers
    const double value = check_integer(L, 2, "value", -2147483648.0, 4294967295.0);
    const auto width = static_cast<unsigned>(check_integer(L, 3, "width", 8, 32));
    if (width != 8 && width != 16 && width != 32) throw Fault("width must be 8, 16 or 32");
    const std::uint32_t mask = 0xFFFFFFFFu >> (32 - width);
    const auto start = static_cast<std::uint32_t>(static_cast<std::int64_t>(value)) & mask;
    const std::uint32_t polynomial = check_uint32(L, 4, "polynomial") & mask;
    lua_pushnumber(L, self<State>(L).crc.update(width, polynomial, lua_toboolean(L, 5) != 0, start, data));
    return 1;
}

checksum::Fletcher check_fletcher(lua_State *L) { return {check_uint32(L, 2, "a"), check_uint32(L, 3, "b")}; }

// data, a, b -> a, b
int checksum_fletcher16(lua_State *L) {
    checksum::Fletcher state = check_fletcher(L);
    checksum::fletcher16(state, check_string(L, 1, "data"));
    lua_pushnumber(L, state.a);
    lua_pushnumber(L, state.b);
    return 2;
}

// data, a, b, pending? -> a, b, pending?
int checksum_fletcher32(lua_State *L) {
    checksum::Fletcher state = check_fletcher(L);
    if (!is_none(L, 4)) state.pending = static_cast<std::uint8_t>(check_integer(L, 4, "pending", 0, 255));
    checksum::fletcher32(state, check_string(L, 1, "data"));
    lua_pushnumber(L, state.a);
    lua_pushnumber(L, state.b);
    if (!state.pending) return 2;
    lua_pushnumber(L, *state.pending);
    return 3;
}

// data, 128 bits?, hex?, low and high half of the seed?
int checksum_xxh3(lua_State *L) {
    const std::string_view data = check_string(L, 1, "data");
    const std::uint64_t low = is_none(L, 4) ? 0 : check_uint32(L, 4, "seed"), high = is_none(L, 5) ? 0 : check_uint32(L, 5, "seed");
    const std::string digest = checksum::xxh3(data, lua_toboolean(L, 2) != 0, high << 32 | low);
    if (lua_toboolean(L, 3) == 0) {
        push(L, digest);
        return 1;
    }
    std::string hex;
    for (const char byte : digest) {
        hex += "0123456789abcdef"[static_cast<unsigned char>(byte) >> 4];
        hex += "0123456789abcdef"[byte & 15];
    }
    push(L, hex);
    return 1;
}

Id check_id(lua_State *L, int index = 1, const char *name = "id") { return static_cast<Id>(check_integer(L, index, name, 1, 4294967295.0)); }

// of everything with an id
int tcp_abort(lua_State *L) {
    lua_pushboolean(L, self<State>(L).runtime.close(check_id(L), true));
    return 1;
}

#if !defined(LUCID_CLIENT)

int tcp_listen(lua_State *L) {
    ListenOptions options;
    options.host = check_string(L, 1, "host");
    options.port = static_cast<int>(check_integer(L, 2, "port", 0, 65535));
    if (!is_none(L, 3)) options.limit = static_cast<std::size_t>(check_integer(L, 3, "limit", 1, 65535));
    const ListenResult result = self<State>(L).runtime.listen(std::move(options));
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
    lua_pushnumber(L, self<State>(L).runtime.connect(std::move(host), port, static_cast<std::uint64_t>(timeout * 1000) + 1));
    return 1;
}

int tcp_send(lua_State *L) {
    const Id id = check_id(L);
    lua_pushboolean(L, self<State>(L).runtime.send(id, std::string(check_string(L, 2, "data"))));
    return 1;
}

int tcp_close(lua_State *L) {
    lua_pushboolean(L, self<State>(L).runtime.close(check_id(L), false));
    return 1;
}

#endif

// Reads one field of the options, which are the last thing on the stack. `read` gets it at the top. Nothing for nil.
template <typename Read>
void option(lua_State *L, const char *name, Read read, int table = 1) {
    lua_getfield(L, table, name);
    if (lua_type(L, -1) != Nil) read(name);
    lua_settop(L, table);
}

std::uint64_t check_seconds(lua_State *L, const char *name) {
    const double seconds = check_number(L, -1, name);
    if (!(seconds >= 0 && seconds <= 86400)) throw Fault(std::string(name) + " must be from 0 to 86400 seconds");
    return static_cast<std::uint64_t>(std::ceil(seconds * 1000));
}

// The options of a request or a WebSocket.
HttpRequest check_request(lua_State *L) {
    if (lua_type(L, 1) != Table) throw Fault("options must be a table");
    lua_settop(L, 1);
    HttpRequest request;

    const auto text = [&](std::string &out) { return [&, L](const char *name) { out = check_string(L, -1, name); }; };
    lua_getfield(L, 1, "url");
    request.url = check_string(L, -1, "url");
    lua_settop(L, 1);
    option(L, "method", text(request.method));
    option(L, "dns", text(request.dns));
    option(L, "proxy", text(request.proxy));
    option(L, "body", [&](const char *name) { request.body = std::string(check_string(L, -1, name)); });
    option(L, "timeout", [&](const char *name) { request.timeout_ms = check_seconds(L, name); });
    option(L, "connect_timeout", [&](const char *name) { request.connect_timeout_ms = check_seconds(L, name); });
    option(L, "redirects", [&](const char *name) { request.redirects = static_cast<int>(check_integer(L, -1, name, 0, 100)); });
    option(L, "max_size", [&](const char *name) { request.max_size = static_cast<std::uint64_t>(check_integer(L, -1, name, 0, 2147483647)); });
    option(L, "http1", [&](const char *) { request.http1 = lua_toboolean(L, -1) != 0; });
    option(L, "public_only", [&](const char *) { request.public_only = lua_toboolean(L, -1) != 0; });
    option(L, "ip_version", [&](const char *name) {
        request.ip_version = static_cast<int>(check_integer(L, -1, name, 4, 6));
        if (request.ip_version == 5) throw Fault("ip_version must be 4 or 6");
    });
    option(L, "headers", [&](const char *name) {
        if (lua_type(L, -1) != Table) throw Fault("headers must be a table");
        lua_pushnil(L);
        while (lua_next(L, 2) != 0) {
            std::string key(check_string(L, 3, "names of headers"));
            request.headers.emplace_back(std::move(key), check_string(L, 4, name));
            lua_settop(L, 3);
        }
    });
    option(L, "connect", [&](const char *name) {
        if (lua_type(L, -1) != Table) throw Fault("connect must be a table");
        const std::size_t size = lua_objlen(L, 2);
        for (std::size_t i = 1; i <= size; ++i) {
            lua_rawgeti(L, 2, static_cast<int>(i));
            request.connect.emplace_back(check_string(L, 3, name));
            lua_settop(L, 2);
        }
    });

    return request;
}

int http_request(lua_State *L) {
    HttpRequest request = check_request(L);
    option(L, "stream", [&](const char *) { request.stream = lua_toboolean(L, -1) != 0; });
    option(L, "body_size", [&](const char *name) { request.body_size = static_cast<std::uint64_t>(check_integer(L, -1, name, 0, 9007199254740991.0)); });
    lua_pushnumber(L, self<State>(L).runtime.request(std::move(request)));
    return 1;
}

int http_send(lua_State *L) {
    const Id id = check_id(L);
    lua_pushboolean(L, self<State>(L).runtime.send_body(id, std::string(check_string(L, 2, "data"))));
    return 1;
}

int http_finish(lua_State *L) {
    lua_pushboolean(L, self<State>(L).runtime.end_body(check_id(L)));
    return 1;
}

// id, on
int http_pause(lua_State *L) {
    lua_pushboolean(L, self<State>(L).runtime.pause(check_id(L), lua_toboolean(L, 2) != 0));
    return 1;
}

int ws_connect(lua_State *L) {
    HttpRequest request = check_request(L);
    request.websocket = true;
    option(L, "compression", [&](const char *) { request.compression = lua_toboolean(L, -1) != 0; });
    lua_pushnumber(L, self<State>(L).runtime.request(std::move(request)));
    return 1;
}

// id, data, binary?
int ws_send(lua_State *L) {
    const Id id = check_id(L);
    const std::string_view data = check_string(L, 2, "data");
    lua_pushboolean(L, self<State>(L).runtime.send_message(id, std::string(data), lua_toboolean(L, 3) != 0));
    return 1;
}

// id, code?, reason?
int ws_close(lua_State *L) {
    const Id id = check_id(L);
    const int code = is_none(L, 2) ? 1000 : static_cast<int>(check_integer(L, 2, "code", 1000, 4999));
    std::string reason;
    if (!is_none(L, 3)) reason = check_string(L, 3, "reason");
    lua_pushboolean(L, self<State>(L).runtime.close_socket(id, code, std::move(reason)));
    return 1;
}

int tcp_unsent(lua_State *L) {
    const auto size = self<State>(L).runtime.unsent(check_id(L));
    if (!size) return 0;
    lua_pushnumber(L, static_cast<double>(*size));
    return 1;
}

std::string check_name(lua_State *L, int index, const char *name) {
    const auto text = check_string(L, index, name);
    if (text.empty() || text.size() > 1024 || text.find('\0') != std::string_view::npos) throw Fault(std::string(name) + " is not a name");
    return std::string(text);
}

// name, type?, servers?
int dns_query(lua_State *L) {
    std::string name = check_name(L, 1, "name");
    const int type = is_none(L, 2) ? 1 : static_cast<int>(check_integer(L, 2, "type", 1, 65535));
    std::string servers = is_none(L, 3) ? std::string() : check_name(L, 3, "servers");
    Runtime &runtime = self<State>(L).runtime;
    if (runtime.limits().network && !servers.empty()) throw Fault("clients use the DNS servers of the system");
    return push_job(L, runtime.query_dns(std::move(name), type, std::move(servers)));
}

// host, family?
int dns_lookup(lua_State *L) {
    std::string host = check_name(L, 1, "host");
    const int family = is_none(L, 2) ? 0 : static_cast<int>(check_integer(L, 2, "family", 4, 6));
    if (family == 5) throw Fault("family must be 4 or 6");
    return push_job(L, self<State>(L).runtime.lookup_dns(std::move(host), family));
}

#if !defined(LUCID_CLIENT)

// The options of a server, those that are not there keep their defaults.
ServeOptions check_serve(lua_State *L) {
    if (lua_type(L, 1) != Table) throw Fault("options must be a table");
    lua_settop(L, 1);
    ServeOptions options;
    const auto seconds = [&](const char *name, std::uint64_t &out) { option(L, name, [&](const char *text) { out = std::max<std::uint64_t>(check_seconds(L, text), 1); }); };
    option(L, "host", [&](const char *name) { options.host = check_string(L, -1, name); });
    option(L, "port", [&](const char *name) { options.port = static_cast<int>(check_integer(L, -1, name, 0, 65535)); });
    option(L, "limit", [&](const char *name) { options.limit = static_cast<std::size_t>(check_integer(L, -1, name, 1, 65535)); });
    option(L, "max_body", [&](const char *name) { options.max_body = static_cast<std::size_t>(check_integer(L, -1, name, 0, 2147483647)); });
    option(L, "keep_alive_count", [&](const char *name) { options.keep_alive_count = static_cast<std::uint64_t>(check_integer(L, -1, name, 1, 9007199254740991.0)); });
    seconds("header_timeout", options.header_timeout_ms);
    seconds("body_timeout", options.body_timeout_ms);
    seconds("write_timeout", options.write_timeout_ms);
    seconds("keep_alive_timeout", options.keep_alive_timeout_ms);
    return options;
}

// Names to a string or a list of strings.
Response check_answer(lua_State *L, int status, int index) {
    Response response;
    response.status = status;
    if (!is_none(L, index)) {
        if (lua_type(L, index) != Table) throw Fault("headers must be a table");
        const int top = lua_gettop(L);
        lua_pushnil(L);
        while (lua_next(L, index) != 0) {
            const std::string name(check_string(L, top + 1, "names of headers"));
            if (lua_type(L, top + 2) == Table) {
                const std::size_t size = lua_objlen(L, top + 2);
                for (std::size_t i = 1; i <= size; ++i) {
                    lua_rawgeti(L, top + 2, static_cast<int>(i));
                    response.headers.emplace_back(name, check_string(L, top + 3, "headers"));
                    lua_settop(L, top + 2);
                }
            } else {
                response.headers.emplace_back(name, check_string(L, top + 2, "headers"));
            }
            lua_settop(L, top + 1);
        }
    }
    if (std::string error = check_response(response); !error.empty()) throw Fault(std::move(error));
    return response;
}

// Id and port or nil and the error.
int push_listener(lua_State *L, const ListenResult &result) {
    if (result.id == 0) {
        lua_pushnil(L);
        push(L, result.error);
        return 2;
    }
    lua_pushnumber(L, result.id);
    lua_pushnumber(L, result.port);
    return 2;
}

// host, port, options?
int udp_open(lua_State *L) {
    UdpOptions options;
    options.host = check_string(L, 1, "host");
    options.port = static_cast<int>(check_integer(L, 2, "port", 0, 65535));
    if (!is_none(L, 3)) {
        if (lua_type(L, 3) != Table) throw Fault("options must be a table");
        lua_settop(L, 3);
        option(L, "reuse", [&](const char *) { options.reuse = lua_toboolean(L, -1) != 0; }, 3);
        option(L, "broadcast", [&](const char *) { options.broadcast = lua_toboolean(L, -1) != 0; }, 3);
        option(L, "groups", [&](const char *name) {
            if (lua_type(L, -1) != Table) throw Fault("groups must be a table");
            const std::size_t size = lua_objlen(L, 4);
            for (std::size_t i = 1; i <= size; ++i) {
                lua_rawgeti(L, 4, static_cast<int>(i));
                options.groups.emplace_back(check_string(L, 5, name));
                lua_settop(L, 4);
            }
        }, 3);
    }
    return push_listener(L, self<State>(L).runtime.open_udp(std::move(options)));
}

// id, address, port, data
int udp_send(lua_State *L) {
    const std::string address(check_string(L, 2, "address"));
    const int port = static_cast<int>(check_integer(L, 3, "port", 1, 65535));
    lua_pushboolean(L, self<State>(L).runtime.send_to(check_id(L), address, port, std::string(check_string(L, 4, "data"))));
    return 1;
}

// path, limit?
int unix_listen(lua_State *L) {
    const std::string path(check_string(L, 1, "path"));
    const auto limit = is_none(L, 2) ? std::size_t{1024} : static_cast<std::size_t>(check_integer(L, 2, "limit", 1, 65535));
    const ListenResult result = self<State>(L).runtime.listen_unix(path, limit);
    if (result.id == 0) return push_listener(L, result);
    lua_pushnumber(L, result.id);
    return 1;
}

// path, timeout?
int unix_connect(lua_State *L) {
    const std::string path(check_string(L, 1, "path"));
    const double timeout = is_none(L, 2) ? 30.0 : check_number(L, 2, "timeout");
    if (!(timeout > 0 && timeout <= 3600)) throw Fault("timeout must be from 0 to 3600 seconds");
    lua_pushnumber(L, self<State>(L).runtime.connect_unix(path, static_cast<std::uint64_t>(timeout * 1000) + 1));
    return 1;
}

// options
int server_listen(lua_State *L) {
    const ListenResult result = self<State>(L).runtime.serve(check_serve(L));
    if (result.id == 0) {
        lua_pushnil(L);
        push(L, result.error);
        return 2;
    }
    lua_pushnumber(L, result.id);
    lua_pushnumber(L, result.port);
    return 2;
}

// options, id
int server_configure(lua_State *L) {
    const Id id = static_cast<Id>(check_integer(L, 2, "id", 1, 4294967295.0));
    self<State>(L).runtime.configure(id, check_serve(L));
    return 0;
}

// id, status, headers?, body?
int server_respond(lua_State *L) {
    const Id id = check_id(L);
    Response response = check_answer(L, static_cast<int>(check_integer(L, 2, "status", 200, 599)), 3);
    response.body = is_none(L, 4) ? std::string() : std::string(check_string(L, 4, "body"));
    lua_pushboolean(L, self<State>(L).runtime.respond(id, std::move(response)));
    return 1;
}

// id, status, headers?, size?
int server_start(lua_State *L) {
    const Id id = check_id(L);
    Response response = check_answer(L, static_cast<int>(check_integer(L, 2, "status", 200, 599)), 3);
    if (!is_none(L, 4)) response.size = static_cast<std::uint64_t>(check_integer(L, 4, "size", 0, 9007199254740991.0));
    lua_pushboolean(L, self<State>(L).runtime.respond(id, std::move(response)));
    return 1;
}

// id, headers?, compression?, max_size?
int server_accept(lua_State *L) {
    const Id id = check_id(L);
    const Response response = check_answer(L, 200, 2);
    const std::uint64_t max_size = is_none(L, 4) ? 16 * 1024 * 1024 : static_cast<std::uint64_t>(check_integer(L, 4, "max_size", 1, 2147483647));
    lua_pushboolean(L, self<State>(L).runtime.accept(id, response, lua_toboolean(L, 3) != 0, max_size));
    return 1;
}

#endif

// --- sounds

using Part = Runtime::Part;

audio::Vector check_vector(lua_State *L, int index, const char *name) {
    return {static_cast<float>(check_number(L, index, name)), static_cast<float>(check_number(L, index + 1, name)), static_cast<float>(check_number(L, index + 2, name))};
}

// options?
int audio_open(lua_State *L) {
    audio::Settings settings;
#if !defined(LUCID_CLIENT)
    if (!is_menu(L)) settings.output = audio::Output::None;  // nobody sits at a server
#endif
    if (!is_none(L, 1)) {
        if (lua_type(L, 1) != Table) throw Fault("options must be a table");
        lua_settop(L, 1);
        option(L, "output", [&](const char *name) {
            const auto text = check_string(L, -1, name);
            if (text == "device") settings.output = audio::Output::Device;
            else if (text == "silent") settings.output = audio::Output::Silent;
            else if (text == "none") settings.output = audio::Output::None;
            else throw Fault("output must be device, silent or none");
        });
        const auto count = [&](std::uint32_t &out, double most) { return [&out, most, L](const char *name) { out = static_cast<std::uint32_t>(check_integer(L, -1, name, 1, most)); }; };
        option(L, "sources", count(settings.sources, 256));
        option(L, "rays", count(settings.rays, 16384));
        option(L, "bounces", count(settings.bounces, 64));
        option(L, "samples", count(settings.samples, 256));
        option(L, "threads", count(settings.threads, 32));
        option(L, "reverb", [&](const char *) { settings.reverb = lua_toboolean(L, -1) != 0; });
        option(L, "reverb_time", [&](const char *name) { settings.reverb_time = static_cast<float>(check_number(L, -1, name)); });
        option(L, "units", [&](const char *name) { settings.units = static_cast<float>(check_number(L, -1, name)); });
    }
    Runtime &runtime = self<State>(L).runtime;
    if (runtime.limits().scenes != Limits{}.scenes) {
        // what the processor of a player is not used up by
        settings.sources = std::min(settings.sources, 64u);
        settings.rays = std::min(settings.rays, 4096u);
        settings.bounces = std::min(settings.bounces, 16u);
        settings.samples = std::min(settings.samples, 32u);
        settings.threads = std::min(settings.threads, 4u);
        settings.reverb_time = std::min(settings.reverb_time, 4.0f);
    }
    return push_job(L, runtime.open_audio(settings));
}

int audio_close(lua_State *L) {
    lua_pushboolean(L, self<State>(L).runtime.close_audio(check_id(L, 1, "scene")));
    return 1;
}

int audio_decode(lua_State *L) { return push_job(L, self<State>(L).runtime.decode_audio(check_string(L, 1, "data"))); }

// codec, samples, rate, channels, format?, quality?
int audio_encode(lua_State *L) {
    audio::EncodeJob job;
    const auto codec = audio::find_codec(check_string(L, 1, "codec"));
    if (!codec) throw Fault("codec must be flac, vorbis or opus");
    job.codec = *codec;
    job.data = check_string(L, 2, "samples");
    // what the codec can't store is the result of the job, it may be a sound of anybody
    job.rate = static_cast<std::uint32_t>(check_integer(L, 3, "rate", 0, 0xFFFFFFFF));
    job.channels = static_cast<std::uint32_t>(check_integer(L, 4, "channels", 0, 0xFFFF));
    if (!is_none(L, 5)) {
        const auto samples = audio::find_samples(check_string(L, 5, "format"));
        if (!samples) throw Fault("format must be uint8, int16, int24, int32 or float32");
        job.samples = *samples;
    }
    if (!is_none(L, 6)) job.quality = static_cast<float>(check_number(L, 6, "quality"));
    return push_job(L, self<State>(L).runtime.encode_audio(job));
}

// samples, rate, channels: int16, left and right by turns.
int audio_create(lua_State *L) {
    const std::string_view samples = check_string(L, 1, "samples");
    const auto rate = static_cast<std::uint32_t>(check_integer(L, 2, "rate", 1000, 768000));
    const auto channels = static_cast<std::uint32_t>(check_integer(L, 3, "channels", 1, 2));
    if (samples.empty() || samples.size() % (channels * sizeof(std::int16_t)) != 0) throw Fault("samples: no whole number of frames");
    return push_job(L, self<State>(L).runtime.create_sound(samples, rate, channels));
}

// sound: its samples as int16, nothing if it is gone.
int audio_samples(lua_State *L) {
    const audio::Sound *sound = self<State>(L).runtime.find_sound(check_id(L, 1, "sound"));
    if (sound == nullptr) return 0;
    push(L, {reinterpret_cast<const char *>(sound->samples.data()), sound->size()});
    return 1;
}

int audio_free(lua_State *L) {
    lua_pushboolean(L, self<State>(L).runtime.free_sound(check_id(L, 1, "sound")));
    return 1;
}

double check_property(lua_State *L, int index, const char *name) {
    if (lua_type(L, index) == Boolean) return lua_toboolean(L, index) != 0 ? 1 : 0;
    return check_number(L, index, name);
}

// scene, sound, options?
int audio_play(lua_State *L) {
    const Id scene = check_id(L, 1, "scene"), sound = check_id(L, 2, "sound");
    audio::VoiceSettings settings;
    if (!is_none(L, 3)) {
        if (lua_type(L, 3) != Table) throw Fault("options must be a table");
        lua_settop(L, 3);
        for (const char *key : {"gain", "pitch", "distance", "range", "reverb", "loop", "paused", "priority", "time"}) {
            option(L, key, [&](const char *name) { audio::apply(settings, *audio::find_property(name), check_property(L, -1, name)); }, 3);
        }
        const auto place = [&](float &out) {
            return [&settings, &out, L](const char *name) {
                out = static_cast<float>(check_number(L, -1, name));
                settings.spatial = true;
            };
        };
        option(L, "x", place(settings.position.x), 3);
        option(L, "y", place(settings.position.y), 3);
        option(L, "z", place(settings.position.z), 3);
    }
    return push_job(L, self<State>(L).runtime.play_audio(scene, sound, settings));
}

// Whether the voice still plays, for all functions below.
template <typename Use>
int use_audio(lua_State *L, Part part, Use use) {
    const Id id = check_id(L, 1, "id");
    audio::Engine *engine = self<State>(L).runtime.find_audio(part, id);
    if (engine != nullptr) use(*engine, id);
    lua_pushboolean(L, engine != nullptr);
    return 1;
}

// voice, name, value
int audio_set(lua_State *L) {
    const auto property = audio::find_property(check_string(L, 2, "name"));
    if (!property) throw Fault("unknown property");
    const double value = check_property(L, 3, "value");
    return use_audio(L, Part::Voice, [&](audio::Engine &engine, Id id) { engine.set(id, *property, value); });
}

// voice, x, y, z
int audio_move(lua_State *L) {
    const audio::Vector position = check_vector(L, 2, "position");
    return use_audio(L, Part::Voice, [&](audio::Engine &engine, Id id) { engine.move(id, position); });
}

// voice, fade?
int audio_stop(lua_State *L) {
    const double fade = is_none(L, 2) ? 0 : check_number(L, 2, "fade");
    return use_audio(L, Part::Voice, [&](audio::Engine &engine, Id id) { engine.stop(id, fade); });
}

int audio_time(lua_State *L) {
    const Id id = check_id(L, 1, "voice");
    const audio::Engine *engine = self<State>(L).runtime.find_audio(Part::Voice, id);
    const auto time = engine == nullptr ? std::nullopt : engine->time(id);
    if (!time) return 0;
    lua_pushnumber(L, *time);
    return 1;
}

// scene, position, forward, up: 9 numbers
int audio_listener(lua_State *L) {
    const audio::Vector position = check_vector(L, 2, "position"), forward = check_vector(L, 5, "forward"), up = check_vector(L, 8, "up");
    return use_audio(L, Part::Scene, [&](audio::Engine &engine, Id) { engine.set_listener(position, forward, up); });
}

// scene, name, value
int audio_tune(lua_State *L) {
    const auto tuning = audio::find_tuning(check_string(L, 2, "name"));
    if (!tuning) throw Fault("unknown name");
    const double value = check_number(L, 3, "value");
    return use_audio(L, Part::Scene, [&](audio::Engine &engine, Id) { engine.tune(*tuning, value); });
}

// A string of 32 bit numbers or a list.
template <typename T>
std::vector<T> check_array(lua_State *L, int index, const char *name) {
    if (lua_type(L, index) == Table) {
        const int list = index < 0 ? lua_gettop(L) + index + 1 : index;
        const std::size_t size = lua_objlen(L, list);
        if (size > (std::size_t{1} << 24)) throw Fault(std::string(name) + " has too many numbers");
        std::vector<T> out(size);
        for (std::size_t i = 0; i < size; ++i) {
            lua_rawgeti(L, list, static_cast<int>(i + 1));
            if constexpr (std::is_integral_v<T>) out[i] = static_cast<T>(check_integer(L, -1, name, -2147483648.0, 2147483647.0));
            else out[i] = static_cast<T>(check_number(L, -1, name));
            lua_settop(L, -2);
        }
        return out;
    }
    const auto bytes = check_string(L, index, name);
    if (bytes.size() % sizeof(T) != 0) throw Fault(std::string(name) + " must have 4 bytes for each number");
    std::vector<T> out(bytes.size() / sizeof(T));
    if (!out.empty()) std::memcpy(out.data(), bytes.data(), bytes.size());
    return out;
}

// scene, vertices, triangles, materials, values, movable?
int audio_mesh(lua_State *L) {
    const Id scene = check_id(L, 1, "scene");
    audio::Mesh mesh;
    mesh.vertices = check_array<float>(L, 2, "vertices");
    mesh.triangles = check_array<std::int32_t>(L, 3, "triangles");
    mesh.materials = check_array<std::int32_t>(L, 4, "materials");
    mesh.values = check_array<float>(L, 5, "values");
    mesh.movable = lua_toboolean(L, 6) != 0;
    if (std::string error = audio::check(mesh); !error.empty()) throw Fault(error);
    return push_job(L, self<State>(L).runtime.add_mesh(scene, std::move(mesh)));
}

// mesh, 12 numbers
int audio_place(lua_State *L) {
    std::array<float, 12> matrix{};
    for (std::size_t i = 0; i < matrix.size(); ++i) matrix[i] = static_cast<float>(check_number(L, static_cast<int>(i) + 2, "matrix"));
    return use_audio(L, Part::Mesh, [&](audio::Engine &engine, Id id) { engine.place(id, matrix); });
}

int audio_remove(lua_State *L) {
    lua_pushboolean(L, self<State>(L).runtime.remove_mesh(check_id(L, 1, "mesh")));
    return 1;
}

// scene, from, to: 6 numbers
int audio_trace(lua_State *L) {
    const Id scene = check_id(L, 1, "scene");
    const audio::Vector from = check_vector(L, 2, "from");
    return push_job(L, self<State>(L).runtime.trace_audio(scene, from, check_vector(L, 5, "to")));
}

// scene, frames: float32 left and right by turns, nothing if the scene is not ready or has an output.
int audio_render(lua_State *L) {
    const Id scene = check_id(L, 1, "scene");
    const auto frames = static_cast<std::size_t>(check_integer(L, 2, "frames", 1, audio::kRate));
    audio::Engine *engine = self<State>(L).runtime.find_audio(Part::Scene, scene);
    if (engine == nullptr) return 0;
    std::vector<float> samples(frames * 2);
    if (!engine->render(samples.data(), frames)) return 0;
    push(L, {reinterpret_cast<const char *>(samples.data()), samples.size() * sizeof(float)});
    return 1;
}

// --- physics

physics::Vector check_place(lua_State *L, int index, const char *name) {
    const audio::Vector value = check_vector(L, index, name);
    const physics::Vector out{value.x, value.y, value.z};
    if (!physics::is_usable(out)) throw Fault(std::string(name) + " is not usable");
    return out;
}

physics::Vector check_strength(lua_State *L, int index, const char *name) {
    const audio::Vector value = check_vector(L, index, name);
    const physics::Vector out{value.x, value.y, value.z};
    if (!physics::is_strength(out)) throw Fault(std::string(name) + " is not usable");
    return out;
}

// w, x, y, z
physics::Rotation check_rotation(lua_State *L, int index) {
    physics::Rotation out;
    out.w = static_cast<float>(check_number(L, index, "rotation"));
    out.x = static_cast<float>(check_number(L, index + 1, "rotation"));
    out.y = static_cast<float>(check_number(L, index + 2, "rotation"));
    out.z = static_cast<float>(check_number(L, index + 3, "rotation"));
    if (!physics::is_usable(out)) throw Fault("rotation is not usable");
    return out;
}

// The bit library of Lua makes signed integers.
std::uint32_t check_bits(lua_State *L, int index, const char *name) {
    return static_cast<std::uint32_t>(static_cast<std::int64_t>(check_integer(L, index, name, -2147483648.0, 4294967295.0)));
}

physics::ShapeJob check_shape(lua_State *L) {
    using Kind = physics::ShapeJob::Kind;
    if (lua_type(L, 1) != Table) throw Fault("options must be a table");
    lua_settop(L, 1);
    physics::ShapeJob job;
    option(L, "kind", [&](const char *name) {
        const auto text = check_string(L, -1, name);
        if (text == "hulls") job.kind = Kind::Hulls;
        else if (text == "mesh") job.kind = Kind::Mesh;
        else if (text == "sphere") job.kind = Kind::Sphere;
        else if (text == "capsule") job.kind = Kind::Capsule;
        else throw Fault("kind must be hulls, mesh, sphere or capsule");
    });
    option(L, "radius", [&](const char *name) { job.radius = static_cast<float>(check_number(L, -1, name)); });
    option(L, "height", [&](const char *name) { job.height = static_cast<float>(check_number(L, -1, name)); });
    option(L, "points", [&](const char *name) { job.points = check_array<float>(L, -1, name); });
    option(L, "counts", [&](const char *name) { job.counts = check_array<std::int32_t>(L, -1, name); });
    option(L, "triangles", [&](const char *name) { job.triangles = check_array<std::int32_t>(L, -1, name); });
    option(L, "surfaces", [&](const char *name) { job.surfaces = check_array<std::int32_t>(L, -1, name); });
    option(L, "lenient", [&](const char *) { job.lenient = lua_toboolean(L, -1) != 0; });
    // friction, elasticity and density of each one, its id is the place in the list from 0
    option(L, "materials", [&](const char *name) {
        const auto values = check_array<float>(L, -1, name);
        if (values.size() % 3 != 0 || values.size() > 3 * 65536) throw Fault("materials must have 3 numbers for each one");
        for (std::size_t i = 0; i < values.size(); i += 3) job.materials.push_back({static_cast<std::uint32_t>(i / 3), values[i], values[i + 1], values[i + 2]});
    });
    if (job.materials.empty()) job.materials.emplace_back();
    return job;
}

// -> scene
int light_open(lua_State *L) { return push_job(L, self<State>(L).runtime.open_light()); }

int light_close(lua_State *L) {
    lua_pushboolean(L, self<State>(L).runtime.close_light(check_id(L, 1, "scene")));
    return 1;
}

// scene, records
int light_change(lua_State *L) {
    const Id scene = check_id(L, 1, "scene");
    return push_job(L, self<State>(L).runtime.change_light(scene, check_string(L, 2, "records")));
}

// scene, pixels
int light_bake(lua_State *L) {
    const Id scene = check_id(L, 1, "scene");
    return push_job(L, self<State>(L).runtime.bake_light(scene, check_string(L, 2, "pixels")));
}

// options -> shape, volume, radius or nil, error
int physics_shape(lua_State *L) {
    std::string error;
    Runtime &runtime = self<State>(L).runtime;
    const Id id = runtime.make_shape(check_shape(L), error);
    if (id == 0) {
        lua_pushnil(L);
        push(L, error);
        return 2;
    }
    const physics::ShapePtr shape = runtime.find_shape(id);
    lua_pushnumber(L, id);
    lua_pushnumber(L, shape->volume());
    lua_pushnumber(L, shape->radius());
    return 3;
}

int physics_run(lua_State *L) { return push_job(L, self<State>(L).runtime.build_shape(check_shape(L))); }

int physics_free(lua_State *L) {
    lua_pushboolean(L, self<State>(L).runtime.free_shape(check_id(L, 1, "shape")));
    return 1;
}

// bodies?, gravity?
int physics_open(lua_State *L) {
    physics::WorldSettings settings;
    if (!is_none(L, 1)) settings.bodies = static_cast<std::uint32_t>(check_integer(L, 1, "bodies", 1, 65536));
    if (!is_none(L, 2)) settings.gravity = check_place(L, 2, "gravity");
    return push_job(L, self<State>(L).runtime.open_world(settings));
}

int physics_close(lua_State *L) {
    lua_pushboolean(L, self<State>(L).runtime.close_world(check_id(L, 1, "world")));
    return 1;
}

physics::World &check_world(lua_State *L) {
    physics::World *world = self<State>(L).runtime.find_world(check_id(L, 1, "world"));
    if (world == nullptr) throw Fault("there is no such world");
    return *world;
}

physics::ShapePtr check_shape_id(lua_State *L, int index) {
    physics::ShapePtr shape = self<State>(L).runtime.find_shape(check_id(L, index, "shape"));
    if (shape == nullptr) throw Fault("there is no such shape");
    return shape;
}

// world, name, value
int physics_tune(lua_State *L) {
    physics::World &world = check_world(L);
    const auto tuning = physics::find_tuning(check_string(L, 2, "name"));
    if (!tuning) throw Fault("unknown name");
    world.tune(*tuning, check_number(L, 3, "value"));
    return 0;
}

// world, shape, kind, position, rotation, options? -> body, mass
int physics_add(lua_State *L) {
    physics::World &world = check_world(L);
    physics::BodySettings settings;
    settings.shape = check_shape_id(L, 2);
    const auto kind = check_string(L, 3, "kind");
    if (kind == "static") settings.kind = physics::Kind::Static;
    else if (kind == "kinematic") settings.kind = physics::Kind::Kinematic;
    else if (kind == "dynamic") settings.kind = physics::Kind::Dynamic;
    else throw Fault("kind must be static, kinematic or dynamic");
    if (settings.kind == physics::Kind::Dynamic && !settings.shape->solid()) throw Fault("a mesh can not be dynamic");
    settings.position = check_place(L, 4, "position");
    settings.rotation = check_rotation(L, 7);
    if (!is_none(L, 11)) {
        if (lua_type(L, 11) != Table) throw Fault("options must be a table");
        lua_settop(L, 11);
        const auto number = [&](const char *key, float &out) {
            option(L, key, [&](const char *name) {
                out = static_cast<float>(check_number(L, -1, name));
                if (!std::isfinite(out)) throw Fault(std::string(name) + " must be finite");
            }, 11);
        };
        const auto bits = [&](const char *key, std::uint32_t &out) { option(L, key, [&](const char *name) { out = check_bits(L, -1, name); }, 11); };
        const auto flag = [&](const char *key, bool &out) { option(L, key, [&](const char *) { out = lua_toboolean(L, -1) != 0; }, 11); };
        number("mass", settings.mass);
        number("friction", settings.friction);
        number("elasticity", settings.elasticity);
        number("damping", settings.damping);
        number("turn_damping", settings.turn_damping);
        number("max_speed", settings.max_speed);
        number("max_spin", settings.max_spin);
        bits("contents", settings.contents);
        bits("layers", settings.layers);
        bits("mask", settings.mask);
        bits("group", settings.group);
        flag("fast", settings.fast);
        flag("asleep", settings.asleep);
    }
    const Id body = world.add(settings);
    if (body == 0) return 0;
    lua_pushnumber(L, body);
    lua_pushnumber(L, world.mass(body));
    return 2;
}

// Whether there is such a body and it can do it, for all functions that change one.
template <typename Use>
int use_body(lua_State *L, Use use) {
    physics::World &world = check_world(L);
    lua_pushboolean(L, use(world, check_id(L, 2, "body")));
    return 1;
}

// world, body, quiet?
int physics_remove(lua_State *L) {
    const bool quiet = lua_toboolean(L, 3) != 0;
    return use_body(L, [&](physics::World &world, Id body) { return world.remove(body, quiet); });
}

// world, body, name, value
int physics_set(lua_State *L) {
    const auto property = physics::find_property(check_string(L, 3, "name"));
    if (!property) throw Fault("unknown property");
    double value = check_property(L, 4, "value");
    // the bit library of Lua makes signed integers
    if (*property == physics::Property::Contents || *property == physics::Property::Group) value = check_bits(L, 4, "value");
    return use_body(L, [&](physics::World &world, Id body) { return world.set(body, *property, value); });
}

int physics_set_shape(lua_State *L) {
    return use_body(L, [&](physics::World &world, Id body) { return world.set_shape(body, check_shape_id(L, 3)); });
}

// world, body, position, rotation
int physics_place(lua_State *L) {
    return use_body(L, [&](physics::World &world, Id body) { return world.place(body, check_place(L, 3, "position"), check_rotation(L, 6)); });
}

// world, body, position, rotation, seconds
int physics_carry(lua_State *L) {
    return use_body(L, [&](physics::World &world, Id body) {
        return world.carry(body, check_place(L, 3, "position"), check_rotation(L, 6), static_cast<float>(check_number(L, 10, "seconds")));
    });
}

// world, body, x, y, z
int physics_velocity(lua_State *L) {
    return use_body(L, [&](physics::World &world, Id body) { return world.set_velocity(body, check_place(L, 3, "velocity")); });
}

int physics_spin(lua_State *L) {
    return use_body(L, [&](physics::World &world, Id body) { return world.set_spin(body, check_place(L, 3, "spin")); });
}

std::optional<physics::Vector> maybe_place(lua_State *L, int index, const char *name) {
    return is_none(L, index) ? std::nullopt : std::optional<physics::Vector>(check_place(L, index, name));
}

// world, body, impulse, position?
int physics_push(lua_State *L) {
    return use_body(L, [&](physics::World &world, Id body) { return world.push(body, check_strength(L, 3, "impulse"), maybe_place(L, 6, "position")); });
}

// world, body, force, position?
int physics_force(lua_State *L) {
    return use_body(L, [&](physics::World &world, Id body) { return world.force(body, check_strength(L, 3, "force"), maybe_place(L, 6, "position")); });
}

// world, body, gravity?
int physics_gravity(lua_State *L) {
    return use_body(L, [&](physics::World &world, Id body) { return world.set_gravity(body, maybe_place(L, 3, "gravity")); });
}

// world, body, position, max_speed, max_spin, max_force, rotation?
int physics_pull(lua_State *L) {
    physics::Target target;
    target.position = check_place(L, 3, "position");
    const auto positive = [&](int index, const char *name) {
        const double value = check_number(L, index, name);
        if (!(value >= 0)) throw Fault(std::string(name) + " must not be negative");
        return static_cast<float>(std::min(value, 1e12));
    };
    target.max_speed = positive(6, "max_speed");
    target.max_spin = positive(7, "max_spin");
    target.max_force = positive(8, "max_force");
    if (!is_none(L, 9)) target.rotation = check_rotation(L, 9);
    return use_body(L, [&](physics::World &world, Id body) { return world.pull(body, target); });
}

// world, body, position, force, push?, taken?
int physics_follow(lua_State *L) {
    physics::Walk walk;
    walk.position = check_place(L, 3, "position");
    const double force = check_number(L, 6, "force");
    if (!(force >= 0)) throw Fault("force must not be negative");
    walk.force = static_cast<float>(std::min(force, 1e12));
    walk.push = maybe_place(L, 7, "push");
    walk.taken = maybe_place(L, 10, "taken").value_or(physics::Vector{});
    return use_body(L, [&](physics::World &world, Id body) { return world.follow(body, walk); });
}

// world, body -> x, y, z or nothing
int physics_struck(lua_State *L) {
    const auto change = check_world(L).struck(check_id(L, 2, "body"));
    if (!change) return 0;
    for (const float value : {change->x, change->y, change->z}) lua_pushnumber(L, value);
    return 3;
}

int physics_release(lua_State *L) {
    return use_body(L, [](physics::World &world, Id body) { return world.release(body); });
}

int physics_wake(lua_State *L) {
    return use_body(L, [](physics::World &world, Id body) { return world.wake(body); });
}

int physics_sleep(lua_State *L) {
    return use_body(L, [](physics::World &world, Id body) { return world.sleep(body); });
}

// world, mins, maxs
int physics_wake_box(lua_State *L) {
    check_world(L).wake(check_place(L, 2, "mins"), check_place(L, 5, "maxs"));
    return 0;
}

// position, rotation, velocity, spin
constexpr int kStateNumbers = 13;
std::array<float, kStateNumbers> numbers_of(const physics::State &state) {
    return {state.position.x, state.position.y, state.position.z, state.rotation.w, state.rotation.x, state.rotation.y, state.rotation.z,
            state.velocity.x, state.velocity.y, state.velocity.z, state.spin.x,     state.spin.y,     state.spin.z};
}

// world, body -> 13 numbers, whether it moves
int physics_find(lua_State *L) {
    const auto state = check_world(L).find(check_id(L, 2, "body"));
    if (!state) return 0;
    for (const float value : numbers_of(*state)) lua_pushnumber(L, value);
    lua_pushboolean(L, state->change == physics::State::Change::Moved);
    return kStateNumbers + 1;
}

int physics_mass(lua_State *L) {
    lua_pushnumber(L, check_world(L).mass(check_id(L, 2, "body")));
    return 1;
}

int physics_count(lua_State *L) {
    lua_pushnumber(L, static_cast<double>(check_world(L).bodies()));
    return 1;
}

// world, seconds, parts? -> awake, overflow
int physics_step(lua_State *L) {
    physics::World &world = check_world(L);
    const double seconds = check_number(L, 2, "seconds");
    if (!(seconds > 0 && seconds <= 1)) throw Fault("seconds must be more than 0 and not more than 1");
    const physics::Step step = world.step(static_cast<float>(seconds), is_none(L, 3) ? 1 : static_cast<int>(check_integer(L, 3, "parts", 1, 32)));
    lua_pushnumber(L, step.awake);
    lua_pushboolean(L, step.overflow);
    return 2;
}

// Fills the table at 2, the caller keeps it: a new one for every step would only be garbage.
struct Filler {
    explicit Filler(lua_State *state) : L(state) {
        if (lua_type(L, 2) != Table) throw Fault("numbers must be a table");
    }
    void add(double value) {
        lua_pushnumber(L, value);
        lua_rawseti(L, 2, ++count);
    }
    lua_State *L;
    int count = 0;
};

// world, numbers -> how many bodies. 15 numbers for each: body, 0 moves, 1 rests, 2 lost, then the ones of find()
int physics_moved(lua_State *L) {
    physics::World &world = check_world(L);
    Filler out(L);
    std::vector<physics::State> &states = self<State>(L).states;
    world.moved(states);
    for (const physics::State &state : states) {
        out.add(state.body);
        out.add(static_cast<double>(state.change));
        for (const float value : numbers_of(state)) out.add(value);
    }
    lua_pushnumber(L, static_cast<double>(states.size()));
    return 1;
}

// world, position, rotation, position, rotation, width, height -> portal, nothing if the world is full. The x axis of both leads into the room
int physics_portal(lua_State *L) {
    physics::World &world = check_world(L);
    physics::PortalSettings settings;
    for (int side = 0; side < 2; ++side) {
        settings.position[side] = check_place(L, 2 + side * 7, "position");
        settings.rotation[side] = check_rotation(L, 5 + side * 7);
    }
    settings.width = static_cast<float>(check_number(L, 16, "width"));
    settings.height = static_cast<float>(check_number(L, 17, "height"));
    for (const float size : {settings.width, settings.height}) {
        if (!(size >= 1 && size <= 65536)) throw Fault("the size must be between 1 and 65536");
    }
    const Id portal = world.open_portal(settings);
    if (portal == 0) return 0;
    lua_pushnumber(L, portal);
    return 1;
}

int physics_close_portal(lua_State *L) {
    lua_pushboolean(L, check_world(L).close_portal(check_id(L, 2, "portal")));
    return 1;
}

// world, numbers -> how many bodies went through a portal in the last step. 3 numbers for each: body, portal, where it entered ( 0 or 1 )
int physics_crossings(lua_State *L) {
    const physics::World &world = check_world(L);
    Filler out(L);
    for (const physics::Crossing &crossing : world.crossings()) {
        out.add(crossing.body);
        out.add(crossing.portal);
        out.add(crossing.side);
    }
    lua_pushnumber(L, static_cast<double>(world.crossings().size()));
    return 1;
}

// world, number, most?
int physics_save(lua_State *L) {
    physics::World &world = check_world(L);
    const auto number = static_cast<std::int64_t>(check_integer(L, 2, "number", 0, 9007199254740991));
    world.save(number, is_none(L, 3) ? 32 : static_cast<std::size_t>(check_integer(L, 3, "most", 1, 1024)));
    return 0;
}

// world, number -> is it known
int physics_restore(lua_State *L) {
    physics::World &world = check_world(L);
    lua_pushboolean(L, world.restore(static_cast<std::int64_t>(check_integer(L, 2, "number", 0, 9007199254740991))));
    return 1;
}

// world, number, numbers, how many bodies, tolerance? -> did something change, nothing without the number. The numbers are like the ones of moved(),
// `2` is one that rested there when it was last heard of
int physics_correct(lua_State *L) {
    physics::World &world = check_world(L);
    const auto number = static_cast<std::int64_t>(check_integer(L, 2, "number", 0, 9007199254740991));
    if (lua_type(L, 3) != Table) throw Fault("numbers must be a table");
    const auto count = static_cast<int>(check_integer(L, 4, "count", 0, 65536));
    const auto tolerance = is_none(L, 5) ? 0.0f : static_cast<float>(check_number(L, 5, "tolerance"));
    if (!(tolerance >= 0 && tolerance <= 1000)) throw Fault("tolerance must be between 0 and 1000");
    lua_settop(L, 4);
    std::vector<physics::State> states, heard;
    int at = 0;
    const auto next = [&] {
        lua_rawgeti(L, 3, ++at);
        const double value = check_number(L, 5, "numbers");
        lua_settop(L, 4);
        return static_cast<float>(value);
    };
    const auto next_vector = [&] {
        const float x = next(), y = next(), z = next();
        return physics::Vector{x, y, z};
    };
    for (int index = 0; index < count; ++index) {
        physics::State state;
        lua_rawgeti(L, 3, ++at);
        state.body = check_id(L, 5, "numbers");
        lua_settop(L, 4);
        const float change = next();
        state.change = change == 0 ? physics::State::Change::Moved : physics::State::Change::Slept;
        state.position = next_vector();
        const float w = next(), x = next(), y = next(), z = next();
        state.rotation = {x, y, z, w};
        state.velocity = next_vector();
        state.spin = next_vector();
        if (!physics::is_usable(state.position) || !physics::is_usable(state.rotation) || !physics::is_usable(state.velocity) || !physics::is_usable(state.spin)) throw Fault("numbers are not usable");
        (change == 2 ? heard : states).push_back(state);
    }
    const physics::Correction result = world.correct(number, states, tolerance, heard);
    if (result == physics::Correction::Unknown) return 0;
    lua_pushboolean(L, result == physics::Correction::Changed);
    return 1;
}

// world, numbers -> how many contacts. 9 numbers for each: first, second, position, normal, speed
int physics_contacts(lua_State *L) {
    const physics::World &world = check_world(L);
    Filler out(L);
    for (const physics::Contact &contact : world.contacts()) {
        out.add(contact.first);
        out.add(contact.second);
        for (const float value : {contact.position.x, contact.position.y, contact.position.z, contact.normal.x, contact.normal.y, contact.normal.z, contact.speed}) out.add(value);
    }
    lua_pushnumber(L, static_cast<double>(world.contacts().size()));
    return 1;
}

// mask?, ignored? ( a body or a list )
physics::Filter check_filter(lua_State *L, int index) {
    physics::Filter filter;
    if (!is_none(L, index)) filter.mask = check_bits(L, index, "mask");
    if (lua_type(L, index + 1) == Table) {
        lua_settop(L, index + 1);
        const std::size_t size = lua_objlen(L, index + 1);
        for (std::size_t i = 1; i <= size; ++i) {
            lua_rawgeti(L, index + 1, static_cast<int>(i));
            filter.ignored.push_back(check_id(L, index + 2, "ignored"));
            lua_settop(L, index + 1);
        }
    } else if (!is_none(L, index + 1)) {
        filter.ignored.push_back(check_id(L, index + 1, "ignored"));
    }
    return filter;
}

// fraction, body, position, normal, depth, material, part or nothing
int push_hit(lua_State *L, const std::optional<physics::Hit> &hit) {
    if (!hit) return 0;
    lua_pushnumber(L, hit->fraction);
    lua_pushnumber(L, hit->body);
    for (const float value : {hit->position.x, hit->position.y, hit->position.z, hit->normal.x, hit->normal.y, hit->normal.z, hit->depth}) lua_pushnumber(L, value);
    lua_pushnumber(L, hit->material);
    lua_pushnumber(L, hit->part);
    return 11;
}

int push_bodies(lua_State *L, const std::vector<Id> &bodies) {
    lua_createtable(L, static_cast<int>(bodies.size()), 0);
    for (std::size_t i = 0; i < bodies.size(); ++i) {
        lua_pushnumber(L, bodies[i]);
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 1;
}

// world, from, way, mask?, ignored?
int physics_ray(lua_State *L) {
    const physics::World &world = check_world(L);
    return push_hit(L, world.ray(check_place(L, 2, "from"), check_place(L, 5, "way"), check_filter(L, 8)));
}

// world, shape, from, rotation, way, mask?, ignored?
int physics_sweep(lua_State *L) {
    const physics::World &world = check_world(L);
    const physics::ShapePtr shape = check_shape_id(L, 2);
    if (!shape->solid()) throw Fault("a mesh can not be moved");
    return push_hit(L, world.sweep(*shape, check_place(L, 3, "from"), check_rotation(L, 6), check_place(L, 10, "way"), check_filter(L, 13)));
}

// world, mins, maxs, from, way, mask?, ignored?
int physics_sweep_box(lua_State *L) {
    const physics::World &world = check_world(L);
    return push_hit(L, world.sweep_box(check_place(L, 2, "mins"), check_place(L, 5, "maxs"), check_place(L, 8, "from"), check_place(L, 11, "way"), check_filter(L, 14)));
}

// world, shape, position, rotation, mask?, ignored?
int physics_touching(lua_State *L) {
    const physics::World &world = check_world(L);
    const physics::ShapePtr shape = check_shape_id(L, 2);
    if (!shape->solid()) throw Fault("a mesh has no inside");
    return push_bodies(L, world.touching(*shape, check_place(L, 3, "position"), check_rotation(L, 6), check_filter(L, 10)));
}

// world, mins, maxs, mask?, ignored?
int physics_touching_box(lua_State *L) {
    const physics::World &world = check_world(L);
    return push_bodies(L, world.touching_box(check_place(L, 2, "mins"), check_place(L, 5, "maxs"), check_filter(L, 8)));
}

// operation, path, data or target?, offset?, length?
files::Request check_file(lua_State *L) {
    using files::Operation;
    static constexpr std::pair<std::string_view, Operation> kNames[] = {
        {"read", Operation::Read},     {"write", Operation::Write},           {"append", Operation::Append},
        {"remove", Operation::Remove}, {"remove_all", Operation::RemoveAll},  {"rename", Operation::Rename},
        {"stat", Operation::Stat},     {"create_folder", Operation::MakeFolder}, {"list", Operation::List},
    };
    const std::string_view name = check_string(L, 1, "operation");
    const auto found = std::find_if(std::begin(kNames), std::end(kNames), [&](const auto &entry) { return entry.first == name; });
    if (found == std::end(kNames)) throw Fault("unknown operation");
    files::Request request;
    request.operation = found->second;
    request.path = check_string(L, 2, "path");
    if (request.operation == Operation::Write || request.operation == Operation::Append) request.data = check_string(L, 3, "data");
    if (request.operation == Operation::Rename) request.target = check_string(L, 3, "target");
    if (!is_none(L, 4)) request.offset = static_cast<std::uint64_t>(check_integer(L, 4, "offset", 0, 9007199254740991.0));
    if (!is_none(L, 5)) request.length = static_cast<std::uint64_t>(check_integer(L, 5, "length", 0, 9007199254740991.0));
    return request;
}

int fs_process(lua_State *L) {
    const files::Request request = check_file(L);
    const files::Reply reply = self<State>(L).runtime.file(request);
    if (!reply.error.empty()) {
        lua_pushnil(L);
        push(L, reply.error);
        return 2;
    }
    switch (request.operation) {
    case files::Operation::Read:
        push(L, reply.data);
        lua_pushnumber(L, static_cast<double>(reply.size));
        return 2;
    case files::Operation::Stat:
        lua_pushnumber(L, static_cast<double>(reply.size));
        lua_pushboolean(L, reply.folder);
        lua_pushnumber(L, reply.modified);
        lua_pushnumber(L, reply.created);
        lua_pushnumber(L, reply.accessed);
        return 5;
    case files::Operation::List:  // files, folders
        for (const bool folders : {false, true}) {
            lua_createtable(L, 0, 0);
            int count = 0;
            for (const files::Entry &entry : reply.entries) {
                if (entry.folder != folders) continue;
                push(L, entry.name);
                lua_rawseti(L, -2, ++count);
            }
        }
        return 2;
    default:
        lua_pushboolean(L, 1);
        return 1;
    }
}

int fs_run(lua_State *L) {
    files::Request request = check_file(L);
    if (request.operation == files::Operation::Stat || request.operation == files::Operation::List) throw Fault("only process can do this");
    return push_job(L, self<State>(L).runtime.start_file(std::move(request)));
}

// folders
int fs_watch(lua_State *L) {
    if (lua_type(L, 1) != Table) throw Fault("folders must be a table");
    lua_settop(L, 1);
    std::vector<std::string> folders;
    const std::size_t size = lua_objlen(L, 1);
    for (std::size_t i = 1; i <= size; ++i) {
        lua_rawgeti(L, 1, static_cast<int>(i));
        folders.emplace_back(check_string(L, 2, "folder"));
        lua_settop(L, 1);
    }
    lua_pushnumber(L, self<State>(L).runtime.watch(folders));
    return 1;
}

void push_list(lua_State *L, const std::vector<std::string> &list) {
    lua_createtable(L, static_cast<int>(list.size()), 0);
    for (std::size_t i = 0; i < list.size(); ++i) {
        push(L, list[i]);
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
}

int hardware(lua_State *L) {
    const system::Hardware &found = system::hardware();
    lua_createtable(L, 0, 5);
    push(L, found.processor);
    lua_setfield(L, -2, "processor");
    lua_pushnumber(L, found.threads);
    lua_setfield(L, -2, "threads");
    push_list(L, found.instructions);
    lua_setfield(L, -2, "instructions");
    lua_pushnumber(L, static_cast<double>(found.memory));
    lua_setfield(L, -2, "memory");
    push_list(L, found.graphics);
    lua_setfield(L, -2, "graphics");
    return 1;
}

// What `debug.getregistry` was before the game replaced it with an empty table.
int registry(lua_State *L) {
    lua_pushvalue(L, kRegistry);
    return 1;
}

void push_library(lua_State *L, State *state) {
    lua_createtable(L, 0, 18);
    lua_pushnumber(L, kVersion);
    lua_setfield(L, -2, "version");
    set_function<poll>(L, "poll", state);
    set_function<hardware>(L, "hardware", state);
    set_function<registry>(L, "registry", state);
    // whether the limits of a client apply
    lua_pushboolean(L, state->runtime.limits().memory != Limits{}.memory);
    lua_setfield(L, -2, "limited");

    lua_createtable(L, 0, 2);
    set_function<compress_process>(L, "process", state);
    set_function<compress_run>(L, "run", state);
    lua_setfield(L, -2, "compress");

    lua_createtable(L, 0, 2);
    set_function<crypto_process>(L, "process", state);
    set_function<crypto_run>(L, "run", state);
    lua_setfield(L, -2, "crypto");

    lua_createtable(L, 0, 1);
    set_function<image_convert>(L, "convert", state);
    lua_setfield(L, -2, "image");

    lua_createtable(L, 0, 2);
    set_function<noise_fill>(L, "fill", state);
    set_function<noise_scatter>(L, "scatter", state);
    lua_setfield(L, -2, "noise");

    lua_createtable(L, 0, 4);
    set_function<light_open>(L, "open", state);
    set_function<light_close>(L, "close", state);
    set_function<light_change>(L, "change", state);
    set_function<light_bake>(L, "bake", state);
    lua_setfield(L, -2, "light");

    lua_createtable(L, 0, 18);
    set_function<audio_open>(L, "open", state);
    set_function<audio_close>(L, "close", state);
    set_function<audio_decode>(L, "decode", state);
    set_function<audio_encode>(L, "encode", state);
    set_function<audio_create>(L, "create", state);
    set_function<audio_samples>(L, "samples", state);
    set_function<audio_free>(L, "free", state);
    set_function<audio_play>(L, "play", state);
    set_function<audio_set>(L, "set", state);
    set_function<audio_move>(L, "move", state);
    set_function<audio_stop>(L, "stop", state);
    set_function<audio_time>(L, "time", state);
    set_function<audio_listener>(L, "listener", state);
    set_function<audio_tune>(L, "tune", state);
    set_function<audio_mesh>(L, "mesh", state);
    set_function<audio_place>(L, "place", state);
    set_function<audio_remove>(L, "remove", state);
    set_function<audio_trace>(L, "trace", state);
    set_function<audio_render>(L, "render", state);
    lua_setfield(L, -2, "audio");

    lua_createtable(L, 0, 42);
    set_function<physics_shape>(L, "shape", state);
    set_function<physics_run>(L, "run", state);
    set_function<physics_free>(L, "free", state);
    set_function<physics_open>(L, "open", state);
    set_function<physics_close>(L, "close", state);
    set_function<physics_tune>(L, "tune", state);
    set_function<physics_add>(L, "add", state);
    set_function<physics_remove>(L, "remove", state);
    set_function<physics_set>(L, "set", state);
    set_function<physics_set_shape>(L, "set_shape", state);
    set_function<physics_place>(L, "place", state);
    set_function<physics_carry>(L, "carry", state);
    set_function<physics_velocity>(L, "velocity", state);
    set_function<physics_spin>(L, "spin", state);
    set_function<physics_push>(L, "push", state);
    set_function<physics_force>(L, "force", state);
    set_function<physics_gravity>(L, "gravity", state);
    set_function<physics_pull>(L, "pull", state);
    set_function<physics_follow>(L, "follow", state);
    set_function<physics_struck>(L, "struck", state);
    set_function<physics_release>(L, "release", state);
    set_function<physics_wake>(L, "wake", state);
    set_function<physics_sleep>(L, "sleep", state);
    set_function<physics_wake_box>(L, "wake_box", state);
    set_function<physics_find>(L, "find", state);
    set_function<physics_mass>(L, "mass", state);
    set_function<physics_count>(L, "count", state);
    set_function<physics_step>(L, "step", state);
    set_function<physics_moved>(L, "moved", state);
    set_function<physics_save>(L, "save", state);
    set_function<physics_restore>(L, "restore", state);
    set_function<physics_correct>(L, "correct", state);
    set_function<physics_contacts>(L, "contacts", state);
    set_function<physics_portal>(L, "portal", state);
    set_function<physics_close_portal>(L, "close_portal", state);
    set_function<physics_crossings>(L, "crossings", state);
    set_function<physics_ray>(L, "ray", state);
    set_function<physics_sweep>(L, "sweep", state);
    set_function<physics_sweep_box>(L, "sweep_box", state);
    set_function<physics_touching>(L, "touching", state);
    set_function<physics_touching_box>(L, "touching_box", state);
    lua_setfield(L, -2, "physics");

    // only if its library is there
    if (shader::available()) {
        lua_createtable(L, 0, 1);
        set_function<shader_compile>(L, "compile", state);
        lua_setfield(L, -2, "shader");
    }

    lua_createtable(L, 0, 5);
    set_function<checksum_adler32>(L, "adler32", state);
    set_function<checksum_crc>(L, "crc", state);
    set_function<checksum_fletcher16>(L, "fletcher16", state);
    set_function<checksum_fletcher32>(L, "fletcher32", state);
    set_function<checksum_xxh3>(L, "xxh3", state);
    lua_setfield(L, -2, "checksum");

#if !defined(LUCID_CLIENT)
    // Any server can run Lua on a client. Raw sockets there would open the player's home network to it, so the client
    // module is built without them: no setting and no Lua code can bring them back.
    lua_createtable(L, 0, 6);
    set_function<tcp_listen>(L, "listen", state);
    set_function<tcp_connect>(L, "connect", state);
    set_function<tcp_send>(L, "send", state);
    set_function<tcp_close>(L, "close", state);
    set_function<tcp_abort>(L, "abort", state);
    set_function<tcp_unsent>(L, "unsent", state);
    lua_setfield(L, -2, "tcp");

    lua_createtable(L, 0, 4);
    set_function<udp_open>(L, "open", state);
    set_function<udp_send>(L, "send", state);
    set_function<tcp_abort>(L, "close", state);
    set_function<tcp_unsent>(L, "unsent", state);
    lua_setfield(L, -2, "udp");

    // the rest is the same as for `tcp`, only if the module is in a game
    if (state->runtime.has_files()) {
        lua_createtable(L, 0, 2);
        set_function<unix_listen>(L, "listen", state);
        set_function<unix_connect>(L, "connect", state);
        lua_setfield(L, -2, "unix");
    }

    // the parts of an answer, its end and WebSockets use the functions of `http` and `ws`
    lua_createtable(L, 0, 5);
    set_function<server_listen>(L, "listen", state);
    set_function<server_configure>(L, "configure", state);
    set_function<server_respond>(L, "respond", state);
    set_function<server_start>(L, "start", state);
    set_function<server_accept>(L, "accept", state);
    lua_setfield(L, -2, "server");
#endif

    lua_createtable(L, 0, 2);
    set_function<dns_query>(L, "query", state);
    set_function<dns_lookup>(L, "lookup", state);
    lua_setfield(L, -2, "dns");

    lua_createtable(L, 0, 6);
    set_function<http_request>(L, "request", state);
    set_function<http_send>(L, "send", state);
    set_function<http_finish>(L, "finish", state);
    set_function<http_pause>(L, "pause", state);
    set_function<tcp_unsent>(L, "unsent", state);
    set_function<tcp_abort>(L, "cancel", state);
    lua_setfield(L, -2, "http");

    lua_createtable(L, 0, 5);
    set_function<ws_connect>(L, "connect", state);
    set_function<ws_send>(L, "send", state);
    set_function<ws_close>(L, "close", state);
    set_function<tcp_abort>(L, "abort", state);
    set_function<tcp_unsent>(L, "unsent", state);
    lua_setfield(L, -2, "ws");

    // only if the module is in a game
    if (state->runtime.has_files()) {
        lua_createtable(L, 0, 5);
        lua_pushboolean(L, state->runtime.scope() == files::Scope::Everything);
        lua_setfield(L, -2, "everywhere");
        set_function<fs_process>(L, "process", state);
        set_function<fs_run>(L, "run", state);
        set_function<fs_watch>(L, "watch", state);
        set_function<tcp_abort>(L, "unwatch", state);
        lua_setfield(L, -2, "fs");
    }

#if defined(LUCID_BENCH)
    push_bench(L);
    lua_setfield(L, -2, "bench");
#endif
}

#if !defined(LUCID_CLIENT)
bool global_is_true(lua_State *L, const char *name) {
    lua_getfield(L, kGlobals, name);
    const bool value = lua_toboolean(L, -1) != 0;
    lua_settop(L, -2);
    return value;
}
#endif

int open(lua_State *L) {
#if !defined(LUCID_CLIENT)
    // somebody renamed the file: sockets and files are nothing for a server that a player joined
    if (global_is_true(L, "CLIENT") && !global_is_true(L, "MENU_DLL")) throw Fault("lucid: this is the module for servers and the menu, clients need gmcl_lucid");
#endif
    State *pointer = nullptr;
    {
        std::lock_guard<std::mutex> lock(runtimes_mutex());
        // `require` runs this every time, functions of the first call still use the first runtime
        std::unique_ptr<State> &slot = runtimes()[state_key(L)];
        if (slot == nullptr) {
            auto state = std::make_unique<State>();
            if (!state->runtime.error().empty()) throw Fault("lucid: " + state->runtime.error());
#if defined(LUCID_CLIENT)
            if (!system::has_option("-lucid_dev")) state->runtime.set_limits(kClientLimits);
            // what a server may not see in the game folder stays unseen
            const files::Scope scope = files::Scope::OnlyData;
#else
            const files::Scope scope = is_menu(L) ? files::Scope::Everything : files::Scope::WriteData;
#endif
            if (std::string root = files::game_folder(); !root.empty()) state->runtime.set_root(std::move(root), scope);
            slot = std::move(state);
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
    std::unique_ptr<lucid::State> state;
    {
        std::lock_guard<std::mutex> lock(lucid::runtimes_mutex());
        if (!lucid::lua::load().empty()) return 0;
        const auto found = lucid::runtimes().find(lucid::state_key(L));
        if (found == lucid::runtimes().end()) return 0;
        state = std::move(found->second);
        lucid::runtimes().erase(found);
    }
    return 0;
}

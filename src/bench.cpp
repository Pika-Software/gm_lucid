// Experiments behind LUCID_BENCH: how much of the work of a call is only moving values between Lua tables and C++.
#include "bench_world.hpp"
#include "lua/bind.hpp"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

namespace lucid {
namespace {

using namespace lua;

int noop(lua_State *L) {
    lua_pushnumber(L, lua_tonumber(L, 1));
    return 1;
}

std::vector<double> read_numbers(lua_State *L, int index) {
    const std::size_t size = lua_objlen(L, index);
    std::vector<double> values(size);
    for (std::size_t i = 0; i < size; ++i) {
        lua_rawgeti(L, index, static_cast<int>(i + 1));
        values[i] = lua_tonumber(L, -1);
        lua_settop(L, -2);
    }
    return values;
}

void push_numbers(lua_State *L, const std::vector<double> &values) {
    lua_createtable(L, static_cast<int>(values.size()), 0);
    for (std::size_t i = 0; i < values.size(); ++i) {
        lua_pushnumber(L, values[i]);
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
}

// n floats of a string at once
int read_floats(lua_State *L) {
    const auto bytes = check_string(L, 1, "bytes");
    const std::size_t count = bytes.size() / 4;
    lua_createtable(L, static_cast<int>(count), 0);
    for (std::size_t i = 0; i < count; ++i) {
        float value;
        std::memcpy(&value, bytes.data() + i * 4, 4);
        lua_pushnumber(L, value);
        lua_rawseti(L, -2, static_cast<int>(i + 1));
    }
    return 1;
}

double corner_angle(double ax, double ay, double az, double bx, double by, double bz) {
    const double x = ay * bz - az * by, y = az * bx - ax * bz, z = ax * by - ay * bx;
    return std::atan2(std::sqrt(x * x + y * y + z * z), ax * bx + ay * by + az * bz);
}

// The method of Mesh3D:computeNormals
std::vector<double> compute_normals(const std::vector<double> &p, const std::vector<std::uint32_t> &indices) {
    std::vector<double> n(p.size());
    for (std::size_t i = 0; i + 2 < indices.size(); i += 3) {
        const std::size_t v[3] = {indices[i] * 3u, indices[i + 1] * 3u, indices[i + 2] * 3u};
        const double abx = p[v[1]] - p[v[0]], aby = p[v[1] + 1] - p[v[0] + 1], abz = p[v[1] + 2] - p[v[0] + 2];
        const double acx = p[v[2]] - p[v[0]], acy = p[v[2] + 1] - p[v[0] + 1], acz = p[v[2] + 2] - p[v[0] + 2];
        double nx = aby * acz - abz * acy, ny = abz * acx - abx * acz, nz = abx * acy - aby * acx;
        const double length = std::sqrt(nx * nx + ny * ny + nz * nz);
        if (length == 0) continue;
        nx /= length, ny /= length, nz /= length;
        double angle[3];
        angle[0] = corner_angle(abx, aby, abz, acx, acy, acz);
        angle[1] = corner_angle(-abx, -aby, -abz, acx - abx, acy - aby, acz - abz);
        angle[2] = 3.14159265358979323846 - angle[0] - angle[1];
        for (int k = 0; k < 3; ++k) {
            n[v[k]] += nx * angle[k], n[v[k] + 1] += ny * angle[k], n[v[k] + 2] += nz * angle[k];
        }
    }
    for (std::size_t i = 0; i + 2 < n.size(); i += 3) {
        const double length = std::sqrt(n[i] * n[i] + n[i + 1] * n[i + 1] + n[i + 2] * n[i + 2]);
        if (length != 0) n[i] /= length, n[i + 1] /= length, n[i + 2] /= length;
    }
    return n;
}

std::vector<std::uint32_t> read_indices(lua_State *L, int index, std::size_t vertices) {
    std::vector<std::uint32_t> out;
    for (const double value : read_numbers(L, index)) {
        if (!(value >= 1 && value <= static_cast<double>(vertices))) throw Fault("index out of range");
        out.push_back(static_cast<std::uint32_t>(value) - 1);
    }
    return out;
}

// tables in, table out
int normals(lua_State *L) {
    const auto positions = read_numbers(L, 1);
    push_numbers(L, compute_normals(positions, read_indices(L, 2, positions.size() / 3)));
    return 1;
}

struct Mesh {
    std::vector<double> positions;
    std::vector<std::uint32_t> indices;
};
Mesh kept;

int keep_mesh(lua_State *L) {
    kept.positions = read_numbers(L, 1);
    kept.indices = read_indices(L, 2, kept.positions.size() / 3);
    return 0;
}

// only the work, the mesh stays in C++
int normals_kept(lua_State *L) {
    const auto result = compute_normals(kept.positions, kept.indices);
    lua_pushnumber(L, result.empty() ? 0 : result.back());
    return 1;
}

// --- protobuf: the Samples message of codec/bench_protobuf.lua, keys on the stack, no checks of utf-8

struct Reader {
    const std::uint8_t *at, *end;
    std::uint64_t varint() {
        std::uint64_t value = 0;
        for (int shift = 0; shift < 64; shift += 7) {
            if (at == end) throw Fault("truncated");
            const std::uint8_t byte = *at++;
            value |= static_cast<std::uint64_t>(byte & 127) << shift;
            if (byte < 128) return value;
        }
        throw Fault("bad varint");
    }
    template <typename T>
    T fixed() {
        if (static_cast<std::size_t>(end - at) < sizeof(T)) throw Fault("truncated");
        T value;
        std::memcpy(&value, at, sizeof(T));
        at += sizeof(T);
        return value;
    }
    Reader part() {
        const std::uint64_t size = varint();
        if (size > static_cast<std::uint64_t>(end - at)) throw Fault("truncated");
        const Reader inner{at, at + size};
        at += size;
        return inner;
    }
};

int decode_samples(lua_State *L) {
    const auto bytes = check_string(L, 1, "bytes");
    lua_settop(L, 1);
    for (const char *key : {"a", "b", "c", "d", "e", "f", "g", "h"}) push(L, key);  // 2 .. 9
    lua_createtable(L, 0, 2);                                                       // 10
    lua_createtable(L, 0, 0);                                                       // 11 items
    lua_createtable(L, 0, 0);                                                       // 12 packed
    int items = 0, packed = 0;

    const auto *data = reinterpret_cast<const std::uint8_t *>(bytes.data());
    Reader in{data, data + bytes.size()};
    while (in.at != in.end) {
        const std::uint64_t tag = in.varint();
        if (tag == (2 << 3 | 2)) {
            Reader part = in.part();
            while (part.at != part.end) {
                lua_pushnumber(L, static_cast<std::int32_t>(part.varint()));
                lua_rawseti(L, 12, ++packed);
            }
            continue;
        }
        if (tag != (1 << 3 | 2)) throw Fault("unexpected field");
        Reader part = in.part();
        lua_createtable(L, 0, 8);
        while (part.at != part.end) {
            const int field = static_cast<int>(part.varint() >> 3);
            if (field < 1 || field > 8) throw Fault("unexpected field");
            lua_pushvalue(L, 1 + field);
            switch (field) {
            case 1: lua_pushnumber(L, static_cast<std::int32_t>(part.varint())); break;
            case 2: {
                const auto value = static_cast<std::uint32_t>(part.varint());
                lua_pushnumber(L, static_cast<std::int32_t>((value >> 1) ^ (~(value & 1) + 1)));
                break;
            }
            case 3: lua_pushnumber(L, part.fixed<double>()); break;
            case 4: lua_pushnumber(L, part.fixed<float>()); break;
            case 5: lua_pushboolean(L, part.varint() != 0); break;
            case 6: lua_pushnumber(L, static_cast<double>(static_cast<std::int64_t>(part.varint()))); break;
            case 7: lua_pushnumber(L, part.fixed<std::uint32_t>()); break;
            case 8: lua_pushnumber(L, static_cast<std::uint32_t>(part.varint())); break;
            }
            lua_rawset(L, -3);
        }
        lua_rawseti(L, 11, ++items);
    }
    lua_pushvalue(L, 11);
    lua_setfield(L, 10, "items");
    lua_pushvalue(L, 12);
    lua_setfield(L, 10, "packed");
    lua_settop(L, 10);
    return 1;
}

int encode_samples(lua_State *L) {
    lua_settop(L, 1);
    for (const char *key : {"a", "b", "c", "d", "e", "f", "g", "h"}) push(L, key);  // 2 .. 9
    push(L, "items");
    lua_rawget(L, 1);  // 10
    push(L, "packed");
    lua_rawget(L, 1);  // 11

    std::string out, part;
    const auto varint = [](std::string &to, std::uint64_t value) {
        while (value > 127) to.push_back(static_cast<char>(value | 128)), value >>= 7;
        to.push_back(static_cast<char>(value));
    };
    const auto fixed = [](std::string &to, auto value) { to.append(reinterpret_cast<const char *>(&value), sizeof(value)); };

    const std::size_t items = lua_objlen(L, 10);
    for (std::size_t i = 1; i <= items; ++i) {
        lua_rawgeti(L, 10, static_cast<int>(i));  // 12
        part.clear();
        for (int field = 1; field <= 8; ++field) {
            lua_pushvalue(L, 1 + field);
            lua_rawget(L, 12);
            const double value = field == 5 ? lua_toboolean(L, -1) : lua_tonumber(L, -1);
            lua_settop(L, 12);
            if (value == 0) continue;  // proto3 leaves defaults out
            static constexpr std::uint8_t wire[] = {0, 0, 0, 1, 5, 0, 0, 5, 0};
            part.push_back(static_cast<char>(field << 3 | wire[field]));
            const auto integer = static_cast<std::int64_t>(value);
            switch (field) {
            case 2: varint(part, static_cast<std::uint32_t>((integer << 1) ^ (integer >> 63))); break;
            case 3: fixed(part, value); break;
            case 4: fixed(part, static_cast<float>(value)); break;
            case 7: fixed(part, static_cast<std::uint32_t>(integer)); break;
            default: varint(part, static_cast<std::uint64_t>(integer)); break;
            }
        }
        lua_settop(L, 11);
        out.push_back(1 << 3 | 2);
        varint(out, part.size());
        out += part;
    }
    part.clear();
    for (const double value : read_numbers(L, 11)) varint(part, static_cast<std::uint64_t>(static_cast<std::int64_t>(value)));
    out.push_back(2 << 3 | 2);
    varint(out, part.size());
    out += part;
    push(L, out);
    return 1;
}

std::unique_ptr<BenchWorld> world;

BenchWorld &the_world() {
    if (!world) throw Fault("no world");
    return *world;
}

int physics_open(lua_State *L) {
    world.reset();
    world = std::make_unique<BenchWorld>(static_cast<int>(check_integer(L, 1, "threads", 0, 32)));
    return 0;
}

int physics_close(lua_State *) {
    world.reset();
    return 0;
}

int physics_box(lua_State *L) {
    float values[7];
    for (int i = 0; i < 7; ++i) values[i] = static_cast<float>(check_number(L, i + 1, "a value"));
    the_world().box(values[0], values[1], values[2], values[3], values[4], values[5], values[6]);
    return 0;
}

int physics_optimize(lua_State *) {
    the_world().optimize();
    return 0;
}

// milliseconds, how many are awake, the limits that were too low
int physics_step(lua_State *L) {
    const auto start = std::chrono::steady_clock::now();
    const int errors = the_world().step(static_cast<float>(check_number(L, 1, "seconds")));
    lua_pushnumber(L, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    lua_pushnumber(L, the_world().awake());
    lua_pushnumber(L, errors);
    return 3;
}

// writes 7 numbers for each body into the table
int physics_read(lua_State *L) {
    int index = 0;
    float place[7];
    for (std::size_t i = 0; i < the_world().size(); ++i) {
        world->read(i, place);
        for (const float value : place) {
            lua_pushnumber(L, value);
            lua_rawseti(L, 1, ++index);
        }
    }
    lua_pushnumber(L, index);
    return 1;
}

}  // namespace

void push_bench(lua_State *L) {
    lua_createtable(L, 0, 8);
    set_function<noop>(L, "noop", nullptr);
    set_function<read_floats>(L, "readFloats", nullptr);
    set_function<normals>(L, "normals", nullptr);
    set_function<keep_mesh>(L, "keepMesh", nullptr);
    set_function<normals_kept>(L, "normalsKept", nullptr);
    set_function<decode_samples>(L, "decodeSamples", nullptr);
    set_function<encode_samples>(L, "encodeSamples", nullptr);
    set_function<physics_open>(L, "physicsOpen", nullptr);
    set_function<physics_close>(L, "physicsClose", nullptr);
    set_function<physics_box>(L, "physicsBox", nullptr);
    set_function<physics_optimize>(L, "physicsOptimize", nullptr);
    set_function<physics_step>(L, "physicsStep", nullptr);
    set_function<physics_read>(L, "physicsRead", nullptr);
}

}  // namespace lucid

// Tests of the core without Lua. Usage: core_test [name]
#include "../src/core/runtime.hpp"
#include "../src/core/system.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <thread>

using namespace lucid;
using Type = Event::Type;

namespace {

int failures = 0;

#define CHECK(condition)                                                          \
    do {                                                                          \
        if (!(condition)) {                                                       \
            std::printf("  %s:%d: %s\n", __FILE__, __LINE__, #condition);         \
            ++failures;                                                           \
        }                                                                         \
    } while (0)

std::optional<Event> wait(Runtime &runtime, int ms = 5000) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < end) {
        if (auto event = runtime.poll()) return event;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return std::nullopt;
}

struct Pair {
    Id server = 0, client = 0, peer = 0;
    int port = 0;
};

Pair connect_pair(Runtime &runtime) {
    Pair pair;
    const ListenResult listening = runtime.listen({"127.0.0.1", 0});
    CHECK(listening.id != 0 && listening.port != 0);
    pair.server = listening.id;
    pair.port = listening.port;
    pair.client = runtime.connect("127.0.0.1", listening.port, 5000);
    for (int i = 0; i < 2; ++i) {
        const auto event = wait(runtime);
        CHECK(event.has_value());
        if (!event) break;
        if (event->type == Type::Accept) pair.peer = event->peer;
        else CHECK(event->type == Type::Connect && event->id == pair.client && event->data == "127.0.0.1");
    }
    CHECK(pair.peer != 0);
    return pair;
}

void echo() {
    Runtime runtime;
    const Pair pair = connect_pair(runtime);
    const std::string bytes("a\0b", 3);
    CHECK(runtime.send(pair.client, bytes));
    auto event = wait(runtime);
    CHECK(event && event->type == Type::Data && event->id == pair.peer && event->data == bytes);
    CHECK(runtime.send(pair.peer, "answer"));
    event = wait(runtime);
    CHECK(event && event->type == Type::Data && event->id == pair.client && event->data == "answer");
}

// the peer stops sending and still gets the whole answer
void half_close() {
    Runtime runtime;
    const Pair pair = connect_pair(runtime);
    runtime.send(pair.client, "question");
    runtime.close(pair.client, false);
    CHECK(!runtime.send(pair.client, "late"));
    auto event = wait(runtime);
    CHECK(event && event->type == Type::Data && event->data == "question");
    event = wait(runtime);
    CHECK(event && event->type == Type::End && event->id == pair.peer);
    runtime.close(pair.peer, false);
    std::map<Id, int> closed;
    for (int i = 0; i < 2; ++i) {
        event = wait(runtime);
        CHECK(event && event->type == Type::Close && event->data.empty());
        if (event) closed[event->id]++;
    }
    CHECK(closed[pair.peer] == 1 && closed[pair.client] == 1);
    CHECK(!wait(runtime, 50));
}

// more than the buffers of the system and the unread limit, sent before anybody reads
void large() {
    Runtime runtime;
    const Pair pair = connect_pair(runtime);
    std::string bytes(48 * 1024 * 1024, '\0');
    for (std::size_t i = 0; i < bytes.size(); ++i) bytes[i] = static_cast<char>((i * 31) >> 7);
    runtime.send(pair.client, bytes);
    runtime.close(pair.client, false);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    std::string received;
    bool ended = false;
    std::size_t first = 0;
    while (!ended) {
        const auto event = wait(runtime);
        CHECK(event.has_value());
        if (!event) break;
        if (event->type == Type::Data) {
            if (first == 0) first = event->link->unread.load() + event->data.size();
            received += event->data;
        }
        ended = event->type == Type::End;
    }
    CHECK(received == bytes);
    CHECK(first <= Runtime::kMaxUnread + 64 * 1024);
}

// a slow peer gets everything that was sent before the end, small and large parts in their order
void slow_peer() {
    Runtime runtime, other;
    const ListenResult listening = runtime.listen({"127.0.0.1", 0});
    const Id reader = other.connect("127.0.0.1", listening.port, 5000);
    const auto accepted = wait(runtime);
    CHECK(accepted && accepted->type == Type::Accept && wait(other));
    if (!accepted) return;
    std::string sent;
    for (int i = 0; i < 60; ++i) {
        std::string part(i % 3 == 0 ? 1 : i % 3 == 1 ? 70000 : 600000, static_cast<char>('a' + i % 26));
        part += std::to_string(i);
        sent += part;
        CHECK(runtime.send(accepted->peer, std::move(part)));
    }
    CHECK(runtime.close(accepted->peer, false));
    std::string received;
    const auto start = std::chrono::steady_clock::now();
    bool ended = false;
    while (!ended && std::chrono::steady_clock::now() - start < std::chrono::seconds(20)) {
        // 4 MB/s
        const double allowed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() * 4e6;
        while (static_cast<double>(received.size()) < allowed && !ended) {
            const auto event = other.poll();
            if (!event) break;
            received += event->data;
            ended = event->type != Type::Data;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    CHECK(received == sent);
    CHECK(std::chrono::steady_clock::now() - start > std::chrono::milliseconds(2500));
    CHECK(other.close(reader, false));
    const auto closed = wait(runtime);
    CHECK(closed && closed->type == Type::Close && closed->data.empty());
}

// writing to a peer that is gone must not kill the process with SIGPIPE
void dead_peer() {
    Runtime runtime;
    const Pair pair = connect_pair(runtime);
    runtime.close(pair.client, true);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    for (int i = 0; i < 20; ++i) {
        runtime.send(pair.peer, std::string(100000, 'x'));
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    int closed = 0;
    while (auto event = wait(runtime, 200)) closed += event->type == Type::Close;
    CHECK(closed == 2);
    CHECK(!runtime.send(pair.peer, "x"));
}

void refused() {
    Runtime runtime;
    const ListenResult taken = runtime.listen({"127.0.0.1", 0});
    const ListenResult again = runtime.listen({"127.0.0.1", taken.port});
    CHECK(again.id == 0 && again.error.find("EADDRINUSE") != std::string::npos);
    CHECK(runtime.listen({"not an address", 0}).id == 0);
    runtime.close(taken.id, false);
    auto event = wait(runtime);
    CHECK(event && event->type == Type::Close && event->id == taken.id);
    const Id id = runtime.connect("127.0.0.1", taken.port, 5000);
    event = wait(runtime);
    CHECK(event && event->type == Type::Close && event->id == id && event->data.find("ECONNREFUSED") != std::string::npos);
    CHECK(!runtime.send(id, "x"));
    CHECK(!wait(runtime, 50));
}

// `localhost` can be ::1 first, the listener is only on 127.0.0.1
void name() {
    Runtime runtime;
    const ListenResult listening = runtime.listen({"127.0.0.1", 0});
    runtime.connect("localhost.", listening.port, 5000);
    bool connected = false;
    for (int i = 0; i < 2; ++i) {
        const auto event = wait(runtime);
        connected |= event && event->type == Type::Connect;
        if (event && event->type == Type::Close) {
            std::printf("  skipped, no such name here: %s\n", event->data.c_str());
            return;
        }
    }
    CHECK(connected);
}

void limit() {
    Runtime runtime;
    const ListenResult listening = runtime.listen({"127.0.0.1", 0, 128, 2});
    for (int i = 0; i < 5; ++i) runtime.connect("127.0.0.1", listening.port, 5000);
    int accepted = 0, dropped = 0;
    while (auto event = wait(runtime, 200)) {
        accepted += event->type == Type::Accept;
        dropped += event->type == Type::End || event->type == Type::Close;
    }
    CHECK(accepted == 2);
    CHECK(dropped == 3);
}

// a listener closed before its new connections were polled
void close_before_accept() {
    Runtime runtime;
    const ListenResult listening = runtime.listen({"127.0.0.1", 0});
    const Id client = runtime.connect("127.0.0.1", listening.port, 5000);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    runtime.close(listening.id, false);
    while (auto event = wait(runtime, 200)) {
        CHECK(event->type != Type::Accept);
        CHECK(event->id == client || event->id == listening.id);
    }
}

// the game changes the map with work in flight, two states at once
void shutdown() {
    for (int i = 0; i < 50; ++i) {
        Runtime other;
        Runtime runtime;
        const ListenResult listening = runtime.listen({"127.0.0.1", 0});
        for (int j = 0; j < 8; ++j) {
            const Id id = other.connect("127.0.0.1", listening.port, 5000);
            CHECK(!other.send(id, "x"));  // not connected yet
            const auto event = i % 2 ? wait(other) : std::nullopt;
            if (event) other.send(event->id, std::string(1 << 20, 'x'));
        }
        if (i % 2) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    const auto start = std::chrono::steady_clock::now();
    {
        Runtime runtime;
        const Pair pair = connect_pair(runtime);
        runtime.send(pair.peer, std::string(64 << 20, 'x'));
        runtime.close(pair.peer, false);
    }
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(1));
}

void hardware() {
    const system::Hardware &found = system::hardware();
    CHECK(!found.processor.empty() && found.threads != 0 && found.memory > 512u * 1024 * 1024);
#if defined(__x86_64__) || defined(_M_X64)
    CHECK(!found.instructions.empty() && found.instructions[0] == "sse2");
#endif
    std::printf("  %s, %u threads, %.1f GiB\n ", found.processor.c_str(), found.threads, static_cast<double>(found.memory) / 1073741824.0);
    for (const std::string &name : found.instructions) std::printf(" %s", name.c_str());
    std::printf("\n");
    for (const std::string &name : found.graphics) std::printf("  %s\n", name.c_str());
    CHECK(!system::has_option("-lucid_dev") && !system::has_option(""));
}

}  // namespace

int main(int argc, char **argv) {
    const std::pair<const char *, void (*)()> tests[] = {
        {"echo", echo}, {"half_close", half_close}, {"large", large}, {"slow_peer", slow_peer}, {"dead_peer", dead_peer}, {"refused", refused},
        {"name", name}, {"limit", limit}, {"close_before_accept", close_before_accept}, {"shutdown", shutdown}, {"hardware", hardware},
    };
    for (const auto &[label, test] : tests) {
        if (argc > 1 && std::strcmp(argv[1], label) != 0) continue;
        const int before = failures;
        test();
        std::printf("%s: %s\n", label, failures == before ? "ok" : "FAILED");
        std::fflush(stdout);
    }
    return failures == 0 ? 0 : 1;
}

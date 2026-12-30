// Tests of UDP, Unix sockets and DNS without Lua. The DNS server is one of our own UDP sockets. Usage: net_test [name],
// net_test --dns <name> <type> [server] asks a real one, tests/dns.py compares that with DNS over HTTPS.
#include "../src/core/runtime.hpp"
#include "../src/core/net.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace lucid;
using namespace std::string_literals;
using Type = Event::Type;
using Clock = std::chrono::steady_clock;

namespace {

int failures = 0;

#define CHECK(condition)                                                  \
    do {                                                                  \
        if (!(condition)) {                                               \
            std::printf("  %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            ++failures;                                                   \
        }                                                                 \
    } while (0)

// Hands every event to `handler` until it returns true.
template <typename Handler>
bool until(Runtime &runtime, Handler handler, int ms = 10000) {
    const auto end = Clock::now() + std::chrono::milliseconds(ms);
    while (Clock::now() < end) {
        if (auto event = runtime.poll()) {
            if (handler(*event)) return true;
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    return false;
}
std::optional<Event> wait_for(Runtime &runtime, Id id, Type type, int ms = 10000) {
    std::optional<Event> out;
    until(runtime, [&](Event &event) {
        if (event.id != id || event.type != type) return false;
        out = std::move(event);
        return true;
    }, ms);
    return out;
}

void udp() {
    Runtime runtime;
    const ListenResult a = runtime.open_udp({"127.0.0.1", 0}), b = runtime.open_udp({"127.0.0.1", 0});
    CHECK(a.id != 0 && a.port != 0 && b.id != 0 && a.port != b.port);
    CHECK(runtime.open_udp({"127.0.0.1", a.port}).id == 0 && runtime.open_udp({"no address", 0}).id == 0);
    for (const std::string &data : {"hello"s, ""s, "\0\xFF"s, std::string(60000, 'x')}) {
        CHECK(runtime.send_to(a.id, "127.0.0.1", b.port, data));
        const auto got = wait_for(runtime, b.id, Type::Datagram);
        CHECK(got && got->data == data && got->address == "127.0.0.1" && got->port == a.port);
    }
    CHECK(!runtime.send_to(a.id, "127.0.0.1", b.port, std::string(Runtime::kMaxDatagram + 1, 'x')));
    CHECK(!runtime.send_to(a.id, "example.com", b.port, "x") && !runtime.send_to(12345, "127.0.0.1", b.port, "x"));
    // nobody is there: the socket goes on
    const ListenResult gone = runtime.open_udp({"127.0.0.1", 0});
    CHECK(runtime.close(gone.id, true) && wait_for(runtime, gone.id, Type::Close));
    for (int i = 0; i < 20; ++i) CHECK(runtime.send_to(a.id, "127.0.0.1", gone.port, "lost"));
    CHECK(runtime.send_to(b.id, "127.0.0.1", a.port, "still"));
    const auto still = wait_for(runtime, a.id, Type::Datagram);
    CHECK(still && still->data == "still");

    // a flood that nobody polls takes no more memory than the limit
    for (int i = 0; i < 300; ++i) {
        while (!runtime.send_to(a.id, "127.0.0.1", b.port, std::string(60000, 'f'))) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (i % 10 == 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    std::size_t bytes = 0;
    while (auto event = runtime.poll()) bytes += event->data.size();
    CHECK(bytes > 60000 && bytes <= Runtime::kMaxUnread);
    CHECK(runtime.unsent(a.id) == 0u);
    CHECK(runtime.send_to(a.id, "127.0.0.1", b.port, "after"));
    const auto after = wait_for(runtime, b.id, Type::Datagram);
    CHECK(after && after->data == "after");
    CHECK(runtime.close(a.id, false) && !runtime.send_to(a.id, "127.0.0.1", b.port, "x"));
    CHECK(wait_for(runtime, a.id, Type::Close));
}

// One socket for both kinds of addresses, and groups.
void udp6() {
    Runtime runtime;
    const ListenResult both = runtime.open_udp({"::", 0}), four = runtime.open_udp({"127.0.0.1", 0});
    if (both.id == 0) {
        std::printf("  no IPv6: %s\n", both.error.c_str());
        return;
    }
    CHECK(runtime.send_to(four.id, "127.0.0.1", both.port, "4"));
    auto got = wait_for(runtime, both.id, Type::Datagram);
    CHECK(got && got->address == "127.0.0.1" && got->port == four.port);
    CHECK(runtime.send_to(both.id, "127.0.0.1", four.port, "back"));
    got = wait_for(runtime, four.id, Type::Datagram);
    CHECK(got && got->data == "back" && got->port == both.port);
    const ListenResult six = runtime.open_udp({"::1", 0});
    CHECK(runtime.send_to(six.id, "::1", both.port, "6"));
    got = wait_for(runtime, both.id, Type::Datagram);
    CHECK(got && got->address == "::1" && got->data == "6");

    UdpOptions options{"0.0.0.0", 0};
    options.reuse = true;
    options.broadcast = true;
    options.groups = {"239.255.77.77"};
    const ListenResult group = runtime.open_udp(options);
    if (group.id == 0) std::printf("  no multicast: %s\n", group.error.c_str());
    options.groups = {"127.0.0.1"};
    CHECK(runtime.open_udp(options).id == 0);
}

struct Folder {
    std::filesystem::path path;
    Folder() {
        path = std::filesystem::temp_directory_path() / ("lucid" + std::to_string(std::random_device()() % 100000));
        std::filesystem::create_directories(path / "data" / "sub");
        std::filesystem::create_directories(path / "cfg");
    }
    ~Folder() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
    std::string root() const { return path.generic_string() + "/"; }
};

// It lets two programs have the same named pipe.
bool is_wine() {
#if defined(_WIN32)
    return GetProcAddress(GetModuleHandleA("ntdll.dll"), "wine_get_version") != nullptr;
#else
    return false;
#endif
}

void local() {
    Folder folder;
    Runtime runtime;
    CHECK(runtime.listen_unix("data/a.sock", 10).id == 0);  // no game folder
    runtime.set_root(folder.root());
    for (const char *bad : {"", "a.sock", "cfg/a.sock", "../a.sock", "/tmp/a.sock", "data/../a.sock", "data", "data/a.dll"}) CHECK(runtime.listen_unix(bad, 10).id == 0);
#if !defined(_WIN32)
    CHECK(runtime.listen_unix("data/none/a.sock", 10).id == 0);
#endif
    const ListenResult server = runtime.listen_unix("data/Sub/a.sock", 1);
    CHECK(server.id != 0);
    if (!is_wine()) CHECK(runtime.listen_unix("data/sub/a.sock", 1).id == 0);
    for (const char *bad : {"/etc/passwd", "../x", "data/none.sock"}) {
        const auto closed = wait_for(runtime, runtime.connect_unix(bad, 1000), Type::Close);
        CHECK(closed && !closed->data.empty());
    }
    const Id client = runtime.connect_unix("data/sub/a.sock", 5000);
    Id peer = 0;
    bool open = false;
    CHECK(until(runtime, [&](Event &event) {
        if (event.type == Type::Accept && event.id == server.id) peer = event.peer;
        if (event.type == Type::Connect && event.id == client) open = event.data.empty() && event.port == 0;
        return peer != 0 && open;
    }));
    const std::string large(3000000, 'u');
    CHECK(runtime.send(client, large));
    std::string got;
    CHECK(until(runtime, [&](Event &event) {
        if (event.type == Type::Data && event.id == peer) got += event.data;
        return got.size() >= large.size();
    }));
    CHECK(got == large);
    CHECK(runtime.send(peer, "answer") && runtime.close(peer, false));
    got.clear();
    CHECK(until(runtime, [&](Event &event) {
        if (event.id != client) return false;
        if (event.type == Type::Data) got += event.data;
        if (event.type == Type::End) runtime.close(client, false);
        return event.type == Type::Close;
    }));
    CHECK(got == "answer");
    CHECK(runtime.close(server.id, false) && wait_for(runtime, server.id, Type::Close));
#if !defined(_WIN32)
    CHECK(!std::filesystem::exists(folder.path / "data" / "sub" / "a.sock"));
    // the owner of the server can let Lua out
    Folder outside;
    Runtime program;
    program.set_root(outside.root());
    CHECK(program.listen_unix("data/database.sock", 10).id != 0);
    std::filesystem::create_symlink(outside.path / "data" / "database.sock", folder.path / "data" / "link.sock");
    CHECK(wait_for(runtime, runtime.connect_unix("data/link.sock", 5000), Type::Connect));
    // a file is no socket and stays
    std::ofstream(folder.path / "data" / "file.txt") << "text";
    CHECK(runtime.listen_unix("data/file.txt", 10).id == 0 && std::filesystem::file_size(folder.path / "data" / "file.txt") == 4);
    // what a dead program left is replaced
    std::filesystem::create_hard_link(outside.path / "data" / "database.sock", folder.path / "data" / "old.sock");
    CHECK(runtime.listen_unix("data/old.sock", 10).id == 0);
    {
        Runtime ends;
        ends.set_root(outside.root());
        const ListenResult left = ends.listen_unix("data/left.sock", 10);
        CHECK(left.id != 0);
        std::filesystem::create_hard_link(outside.path / "data" / "left.sock", folder.path / "data" / "left.sock");
    }
    CHECK(std::filesystem::exists(folder.path / "data" / "left.sock"));
    CHECK(runtime.listen_unix("data/left.sock", 10).id != 0);
#endif
}

// --- DNS

bool has(const std::string &text, const char *part) { return text.find(part) != std::string::npos; }
std::string u8(unsigned value) { return std::string(1, static_cast<char>(value)); }
std::string u16(unsigned value) { return u8(value >> 8 & 255) + u8(value & 255); }
std::string u32(std::uint32_t value) { return u16(value >> 16) + u16(value & 65535); }
std::string name(const std::string &text) {
    std::string out, part;
    for (const char c : text + ".") {
        if (c != '.') {
            part += c;
            continue;
        }
        if (!part.empty()) out += u8(static_cast<unsigned>(part.size())) + part;
        part.clear();
    }
    return out + '\0';
}
std::string record(const std::string &owner, unsigned type, const std::string &data, std::uint32_t ttl = 300) {
    return name(owner) + u16(type) + u16(1) + u32(ttl) + u16(static_cast<unsigned>(data.size())) + data;
}
std::string message(const std::string &question, unsigned type, const std::vector<std::string> &answers, unsigned rcode = 0, const std::vector<std::string> &authority = {}) {
    std::string out = u16(1) + u16(0x8180 | rcode) + u16(1) + u16(static_cast<unsigned>(answers.size())) + u16(static_cast<unsigned>(authority.size())) + u16(0) + name(question) + u16(type) + u16(1);
    for (const std::string &answer : answers) out += answer;
    for (const std::string &one : authority) out += one;
    return out;
}

void records() {
    const std::string hash(4, '\xAB'), ip6 = std::string("\x20\x01\x0D\xB8", 4) + std::string(11, '\0') + "\x01";
    const struct {
        unsigned type;
        std::string wire, text;
    } cases[] = {
        {1, "\x01\x02\x03\x04", "1.2.3.4"},
        {28, ip6, "2001:db8::1"},
        {2, name("ns.a.b"), "ns.a.b."},
        {5, name("c.a.b"), "c.a.b."},
        {12, name("p.a.b"), "p.a.b."},
        {6, name("ns.a") + name("admin.a") + u32(1) + u32(2) + u32(3) + u32(4) + u32(4000000000u), "ns.a. admin.a. 1 2 3 4 4000000000"},
        {15, u16(10) + name("mail.a"), "10 mail.a."},
        {15, u16(0) + name(""), "0 ."},
        {16, u8(5) + "a\"b\\c" + u8(2) + "\x01\xFF", "\"a\\\"b\\\\c\" \"\\001\\255\""},
        {33, u16(1) + u16(2) + u16(27015) + name("game.a"), "1 2 27015 game.a."},
        {35, u16(100) + u16(10) + u8(1) + "S" + u8(7) + "SIP+D2U" + u8(0) + name("_sip._udp.a"), "100 10 \"S\" \"SIP+D2U\" \"\" _sip._udp.a."},
        {43, u16(12345) + u8(13) + u8(2) + hash, "12345 13 2 ABABABAB"},
        {44, u8(4) + u8(2) + hash, "4 2 ABABABAB"},
        {46, u16(1) + u8(13) + u8(2) + u32(300) + u32(1709251199) + u32(1704067200) + u16(777) + name("a.b") + "abcd", "A 13 2 300 20240229235959 20240101000000 777 a.b. YWJjZA=="},
        {46, u16(9999) + u8(13) + u8(2) + u32(300) + u32(0) + u32(4294967295u) + u16(777) + name("a.b") + "abc", "TYPE9999 13 2 300 19700101000000 21060207062815 777 a.b. YWJj"},
        {46, "\1", "\\# 1 01"},
        {48, u16(257) + u8(3) + u8(13) + "ab", "257 3 13 YWI="},
        {52, u8(3) + u8(1) + u8(1) + hash, "3 1 1 ABABABAB"},
        {65, u16(1) + name("") + u16(1) + u16(6) + u8(2) + "h3" + u8(2) + "h2" + u16(3) + u16(2) + u16(443) + u16(4) + u16(8) + "\x01\x02\x03\x04\x05\x06\x07\x08" + u16(6) + u16(16) + ip6,
         "1 . alpn=h3,h2 port=443 ipv4hint=1.2.3.4,5.6.7.8 ipv6hint=2001:db8::1"},
        {64, u16(0) + name("other.a"), "0 other.a."},
        {64, u16(1) + name("") + u16(1) + u16(2) + u8(9) + "x" + u16(2) + u16(0) + u16(700) + u16(2) + "hi", "1 . alpn=\"\\009x\" no-default-alpn key700=\"hi\""},
        {257, u8(0) + u8(5) + "issue" + "ca.org", "0 issue \"ca.org\""},
        {65280, "\x0A\x0B", "\\# 2 0A0B"},
        {65280, "", "\\# 0"},
    };
    for (const auto &one : cases) {
        const dns::Reply reply = dns::parse(message("Test.A", one.type, {record("Test.A", one.type, one.wire)}));
        const bool good = reply.error.empty() && reply.answers.size() == 1 && reply.answers[0].data == one.text && reply.answers[0].type == static_cast<int>(one.type) &&
                          reply.answers[0].name == "test.a" && reply.answers[0].ttl == 300;
        if (!good) std::printf("  type %u: %s [%s] instead of [%s]\n", one.type, reply.error.c_str(), reply.answers.empty() ? "" : reply.answers[0].data.c_str(), one.text.c_str());
        CHECK(good);
    }
    CHECK(!dns::parse("").error.empty() && !dns::parse("abc").error.empty());

    // what a client may not see
    const std::string home = record("x.a", 1, "\xC0\xA8\x01\x05"), open = record("x.a", 1, "\x01\x02\x03\x04"), device = record("5.1.168.192.in-addr.arpa", 12, name("nas.home"));
    dns::Reply reply = dns::parse(message("x.a", 1, {home, open, device}), true);
    CHECK(reply.answers.size() == 1 && reply.answers[0].data == "1.2.3.4");
    reply = dns::parse(message("x.a", 1, {home, open, device}));
    CHECK(reply.answers.size() == 3);
    for (const char *hidden : {"5.1.168.192.in-addr.arpa", "1.0.0.127.IN-ADDR.ARPA.", "168.192.in-addr.arpa", "in-addr.arpa", "1.1.16.172.in-addr.arpa", "x.5.1.168.192.in-addr.arpa",
                               "1.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.8.e.f.ip6.arpa", "8.e.f.ip6.arpa"}) CHECK(dns::is_private_name(hidden));
    for (const char *open_name : {"4.3.2.1.in-addr.arpa", "8.8.8.8.in-addr.arpa.", "8.8.8.8.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.0.6.8.4.0.6.8.4.1.0.0.2.ip6.arpa", "example.com", "arpa"}) CHECK(!dns::is_private_name(open_name));
}

void server() {
    Runtime runtime;
    const ListenResult dns = runtime.open_udp({"127.0.0.1", 0});
    const std::string servers = "127.0.0.1:" + std::to_string(dns.port);
    std::map<std::string, int> asked;
    // a name decides what comes back
    const auto ask = [&](const std::string &question, int type = 1) {
        const Id id = runtime.query_dns(question, type, servers);
        std::optional<Event> out;
        CHECK(until(runtime, [&](Event &event) {
            if (event.type == Type::Datagram) {
                std::string label;
                for (std::size_t i = 12; i < event.data.size() && event.data[i] != 0;) {
                    const auto size = static_cast<std::size_t>(event.data[i]);
                    label += (label.empty() ? "" : ".") + event.data.substr(i + 1, size);
                    i += size + 1;
                }
                ++asked[label];
                std::vector<std::string> answers, authority;
                unsigned rcode = 0;
                if (has(label, "good")) answers = {record(label, 5, name("real.a"), 60), record("real.a", 1, "\x01\x02\x03\x04", 30)};
                if (has(label, "missing")) rcode = 3;
                if (has(label, "missing")) authority = {record("a", 6, name("ns.a") + name("admin.a") + u32(1) + u32(2) + u32(3) + u32(4) + u32(600), 900)};
                if (has(label, "broken")) rcode = 2;
                if (has(label, "silent")) return false;
                std::string reply = message(label, static_cast<unsigned>(type), answers, rcode, authority);
                reply.replace(0, 2, event.data.substr(0, 2));
                if (has(label, "forged")) reply[0] = static_cast<char>(reply[0] ^ 1);
                runtime.send_to(event.id, event.address, event.port, reply);
            }
            if (event.type != Type::Result || event.id != id) return false;
            out = std::move(event);
            return true;
        }, 30000));
        return out.value_or(Event{Type::End});
    };
    Event event = ask("good.a");
    CHECK(event.dns && event.dns->rcode == 0 && !event.dns->truncated && event.dns->answers.size() == 2);
    if (event.dns && event.dns->answers.size() == 2) CHECK(event.dns->answers[0].data == "real.a." && event.dns->answers[1].data == "1.2.3.4" && event.dns->answers[1].ttl == 30);
    event = ask("missing.a");
    CHECK(event.dns && event.dns->rcode == 3 && event.dns->answers.empty() && event.dns->authority.size() == 1 && event.dns->authority[0].type == 6);
    event = ask("empty.a", 28);
    CHECK(event.dns && event.dns->rcode == 0 && event.dns->answers.empty());
    event = ask("broken.a");
    CHECK((event.dns && event.dns->rcode == 2) || event.failed);
    // an own cache would answer that with an old ttl
    ask("good.a");
    CHECK(asked["good.a"] == 2);
    CHECK(wait_for(runtime, runtime.query_dns("a.b", 1, "no address"), Type::Result)->failed);
    CHECK(wait_for(runtime, runtime.query_dns(std::string(300, 'x') + ".a", 1, servers), Type::Result)->failed);

    // no answer: the end does not wait for it, neither does Lua
    Limits limits;
    limits.lookups = 3;
    const auto start = Clock::now();
    {
        Runtime ends;
        ends.set_limits(limits);
        CHECK(ends.query_dns("silent.a", 1, servers) != 0 && ends.query_dns("silent.b", 1, servers) != 0 && ends.query_dns("silent.c", 1, servers) != 0);
        CHECK(ends.query_dns("silent.d", 1, servers) == 0 && ends.lookup_dns("localhost", 0) == 0);
        ends.connect("silent.example.invalid", 80, 5000);
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    CHECK(Clock::now() - start < std::chrono::seconds(2));
}

void lookup() {
    Runtime runtime;
    for (const int family : {4, 6, 0}) {
        const auto event = wait_for(runtime, runtime.lookup_dns("localhost", family), Type::Result, 20000);
        CHECK(event && event->dns && !event->dns->addresses.empty());
        if (!event || !event->dns) continue;
        for (const auto &address : event->dns->addresses) {
            const std::string text = from_address(address).first;
            CHECK((family != 6 && text == "127.0.0.1") || (family != 4 && text == "::1"));
        }
    }
    const auto number = wait_for(runtime, runtime.lookup_dns("1.2.3.4", 0), Type::Result);
    CHECK(number && number->dns && from_address(number->dns->addresses[0]).first == "1.2.3.4");
    // sockets use it too
    const ListenResult listening = runtime.listen({"127.0.0.1", 0});
    const Id client = runtime.connect("LOCALHOST", listening.port, 10000);
    CHECK(wait_for(runtime, client, Type::Connect));
    // a client does not hear of addresses at home
    Runtime limited;
    Limits limits;
    limits.network = true;
    limited.set_limits(limits);
    const auto hidden = wait_for(limited, limited.lookup_dns("localhost", 0), Type::Result);
    CHECK(hidden && hidden->failed);
    const auto device = wait_for(limited, limited.query_dns("1.1.168.192.in-addr.arpa", 12, ""), Type::Result);
    CHECK(device && device->failed);
}

int ask_real(int argc, char **argv) {
    Runtime runtime;
    const auto event = wait_for(runtime, runtime.query_dns(argv[2], std::atoi(argv[3]), argc > 4 ? argv[4] : ""), Type::Result, 30000);
    if (!event || !event->dns) return std::printf("error %s\n", event ? event->data.c_str() : "timeout"), 1;
    std::printf("%d\n", event->dns->rcode);
    for (const auto &one : event->dns->answers) std::printf("%s %d %s\n", one.name.c_str(), one.type, one.data.c_str());
    return 0;
}

}  // namespace

int main(int argc, char **argv) {
    if (argc > 3 && std::strcmp(argv[1], "--dns") == 0) return ask_real(argc, argv);
    const std::pair<const char *, void (*)()> tests[] = {{"udp", udp}, {"udp6", udp6}, {"local", local}, {"records", records}, {"server", server}, {"lookup", lookup}};
    for (const auto &[label, test] : tests) {
        if (argc > 1 && std::strcmp(argv[1], label) != 0) continue;
        const int before = failures;
        test();
        std::printf("%s: %s\n", label, failures == before ? "ok" : "FAILED");
        std::fflush(stdout);
    }
    return failures == 0 ? 0 : 1;
}

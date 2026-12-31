// Tests of the HTTP server without Lua. Usage: server_test [name], or for tests/server.py: server_test --serve,
// which prints its port and answers until its input ends.
#include "../src/core/server.hpp"
#include "../src/core/text.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>

using namespace lucid;
using Type = Event::Type;

namespace {

int failures = 0;

#define CHECK(condition)                                                  \
    do {                                                                  \
        if (!(condition)) {                                               \
            std::printf("  %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            ++failures;                                                   \
        }                                                                 \
    } while (0)

void nap() { std::this_thread::sleep_for(std::chrono::milliseconds(1)); }

// Our server, a raw client and what Lua would do in one place.
struct Site {
    Runtime runtime, clients;
    Id id = 0;
    int port = 0;
    std::vector<Event> requests;            // that `handler` got
    std::map<Id, std::string> closed;       // by request
    std::function<void(Event &event)> handler;
    std::function<void(Event &event)> other;  // Message and Close of WebSockets

    struct Client {
        std::string received;
        bool connected = false, ended = false, closed = false;
    };
    std::map<Id, Client> sockets;

    explicit Site(ServeOptions options = {}) {
        options.host = "127.0.0.1";
        const ListenResult result = runtime.serve(options);
        CHECK(result.id != 0);
        id = result.id;
        port = result.port;
        handler = [this](Event &event) { answer(event.peer, 200, event.request->method + " " + event.request->target + " " + event.request->body); };
    }

    bool answer(Id request, int status, std::string body, std::vector<std::pair<std::string, std::string>> headers = {}) {
        Response response;
        response.status = status;
        response.headers = std::move(headers);
        response.body = std::move(body);
        return runtime.respond(request, std::move(response));
    }

    void step() {
        while (auto event = runtime.poll()) {
            if (event->type == Type::Request) {
                handler(*event);
                requests.push_back(std::move(*event));
            } else {
                if (event->type == Type::Close) closed[event->id] = event->data;
                if (other) other(*event);
            }
        }
        while (auto event = clients.poll()) {
            Client &client = sockets[event->id];
            if (event->type == Type::Connect) client.connected = true;
            if (event->type == Type::Data) client.received += event->data;
            if (event->type == Type::End) client.ended = true;
            if (event->type == Type::Close) client.closed = true;
        }
    }

    bool until(const std::function<bool()> &check, int ms = 5000) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        for (;;) {
            step();
            if (check()) return true;
            if (std::chrono::steady_clock::now() > end) return false;
            nap();
        }
    }

    Id connect() {
        const Id client = clients.connect("127.0.0.1", port, 5000);
        CHECK(until([&] { return sockets[client].connected; }));
        return client;
    }

    // Everything the server says until it closes.
    std::string ask(const std::string &text) {
        const Id client = connect();
        clients.send(client, text);
        CHECK(until([&] { return sockets[client].ended || sockets[client].closed; }));
        clients.close(client, true);
        return sockets[client].received;
    }

    std::string read(Id client, std::size_t size, int ms = 5000) {
        until([&] { return sockets[client].received.size() >= size; }, ms);
        return sockets[client].received;
    }
    std::string read_to(Id client, const std::string &text) {
        CHECK(until([&] { return sockets[client].received.find(text) != std::string::npos; }));
        return std::exchange(sockets[client].received, {});
    }
};

bool has(const std::string &text, const std::string &part) { return text.find(part) != std::string::npos; }
int status_of(const std::string &text) { return text.size() > 12 && text.compare(0, 9, "HTTP/1.1 ") == 0 ? std::stoi(text.substr(9, 3)) : 0; }
std::string body_of(const std::string &text) { return has(text, "\r\n\r\n") ? text.substr(text.find("\r\n\r\n") + 4) : ""; }

const std::string kClose = "Host: a\r\nConnection: close\r\n\r\n";

void simple() {
    Site site;
    const std::string got = site.ask("GET /a?b=c HTTP/1.1\r\nX-One: 1\r\nx-one:  2 \r\n" + kClose);
    CHECK(status_of(got) == 200 && body_of(got) == "GET /a?b=c " && has(got, "\r\nContent-Length: 11\r\n") && has(got, "\r\nDate: ") && has(got, "\r\nConnection: close\r\n"));
    const Incoming &seen = *site.requests[0].request;
    CHECK(seen.headers == "X-One: 1\r\nx-one: 2\r\nHost: a\r\nConnection: close\r\n");
    CHECK(seen.address == "127.0.0.1" && seen.port != 0 && seen.local_address == "127.0.0.1" && seen.local_port == site.port && !seen.socket);
    CHECK(site.until([&] { return site.closed.count(site.requests[0].peer) == 1; }));
    CHECK(site.closed[site.requests[0].peer].empty());
    CHECK(!site.answer(site.requests[0].peer, 200, "again"));

    CHECK(body_of(site.ask("POST / HTTP/1.1\r\nContent-Length: 5\r\n" + kClose + "hello")) == "POST / hello");
    CHECK(body_of(site.ask("POST / HTTP/1.1\r\nTransfer-Encoding: chunked\r\n" + kClose + "3\r\nabc\r\n2;x=y\r\nde\r\n0\r\nTrailer: x\r\n\r\n")) == "POST / abcde");
    CHECK(!has(site.requests.back().request->headers, "Trailer"));
    CHECK(body_of(site.ask("GET http://game.example/x?y HTTP/1.1\r\n" + kClose)) == "GET /x?y ");
    CHECK(body_of(site.ask("GET http://game.example?y HTTP/1.1\r\n" + kClose)) == "GET /?y ");
    CHECK(body_of(site.ask("OPTIONS * HTTP/1.1\r\n" + kClose)) == "OPTIONS * ");
    // HEAD has the size but no body
    const std::string head = site.ask("HEAD /abc HTTP/1.1\r\n" + kClose);
    CHECK(has(head, "Content-Length: 10\r\n") && body_of(head).empty());
    // 1.0 without Host
    const std::string old = site.ask("GET / HTTP/1.0\r\n\r\n");
    CHECK(status_of(old) == 200 && body_of(old) == "GET / ");
}

void keep_alive() {
    ServeOptions options;
    options.keep_alive_count = 5;
    Site site(options);
    // one connection, requests in one piece, then byte by byte
    const Id client = site.connect();
    site.clients.send(client, "GET /1 HTTP/1.1\r\nHost: a\r\n\r\nPOST /2 HTTP/1.1\r\nHost: a\r\nContent-Length: 3\r\n\r\nabcGET /3 HTTP/1.1\r\nHost: a\r\n\r\n");
    std::string got = site.read_to(client, "GET /3 ");
    CHECK(got.find("GET /1 ") < got.find("POST /2 abc") && !has(got, "Connection: close"));
    for (const char c : std::string("\r\nPOST /4 HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\n\r\n2\r\nxy\r\n0\r\n\r\n")) {
        site.clients.send(client, std::string(1, c));
        nap();
    }
    CHECK(!has(site.read_to(client, "POST /4 xy"), "Connection: close"));
    site.clients.send(client, "GET /5 HTTP/1.1\r\nHost: a\r\n\r\n");
    CHECK(has(site.read_to(client, "GET /5 "), "Connection: close"));
    CHECK(site.until([&] { return site.sockets[client].ended; }));
    CHECK(site.requests.size() == 5);

    const Id old = site.connect();
    site.clients.send(old, "GET /old HTTP/1.0\r\nConnection: keep-alive\r\n\r\n");
    CHECK(has(site.read_to(old, "GET /old "), "Connection: keep-alive"));
    CHECK(!site.sockets[old].ended);

    // new options also count for connections that are already open
    options.max_body = 2;
    site.runtime.configure(site.id, options);
    site.clients.send(old, "POST /big HTTP/1.1\r\nHost: a\r\nContent-Length: 3\r\n\r\nabc");
    CHECK(has(site.read_to(old, "413"), "HTTP/1.1 413"));
}

void refused() {
    ServeOptions options;
    options.max_body = 1000;
    options.max_head = 2000;
    Site site(options);
    const std::pair<int, std::string> cases[] = {
        {400, "hello\r\n\r\n"},
        {400, "GET / HTTP/1.1\r\n\r\n"},                                                   // no Host
        {400, "GET / HTTP/1.1\r\nHost: a\r\nHost: b\r\n\r\n"},
        {400, "GET / HTTP/1.1\r\nHost: a\r\nBad Name: b\r\n\r\n"},
        {400, "GET / HTTP/1.1\r\nHost: a\r\nX: a\rb\r\n\r\n"},
        // ways to hide a second request from a proxy
        {400, "POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 3\r\nContent-Length: 4\r\n\r\nabcd"},
        {400, "POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 3\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n"},
        {400, "POST / HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\nContent-Length: 3\r\n\r\n0\r\n\r\n"},
        {400, "POST / HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: gzip\r\n\r\n"},
        {400, "POST / HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked, x\r\n\r\n"},
        {400, "POST / HTTP/1.1\r\nHost: a\r\nContent-Length: +3\r\n\r\nabc"},
        {400, "POST / HTTP/1.1\r\nHost: a\r\nContent-Length: -1\r\n\r\n"},
        {400, "POST / HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\n\r\nz\r\n"},
        {400, "POST / HTTP/1.1\r\nHost: a\r\nTransfer-Encoding : chunked\r\n\r\n0\r\n\r\n"},
        {413, "POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 1001\r\n\r\n"},
        {413, "POST / HTTP/1.1\r\nHost: a\r\nTransfer-Encoding: chunked\r\n\r\n3E9\r\n" + std::string(1001, 'a')},
        {431, "GET / HTTP/1.1\r\nHost: a\r\nX: " + std::string(3000, 'a') + "\r\n\r\n"},
        {431, "GET /" + std::string(3000, 'a')},
        {431, "GET / HTTP/1.1\r\nHost: a\r\n" + [] { std::string many; for (int i = 0; i < 200; ++i) many += "A: \r\n"; return many; }()},
        {501, "CONNECT a:1 HTTP/1.1\r\nHost: a\r\n\r\n"},
    };
    for (const auto &[status, text] : cases) {
        const std::string got = site.ask(text);
        if (status_of(got) != status) std::printf("  %d instead of %d: %s\n", status_of(got), status, text.substr(0, 90).c_str()), ++failures;
        CHECK(has(got, "Connection: close"));
    }
    CHECK(site.ask("PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n").compare(0, 9, "HTTP/1.1 ") == 0);
    CHECK(site.requests.empty());
    CHECK(body_of(site.ask("POST / HTTP/1.1\r\nContent-Length: 1000\r\n" + kClose + std::string(1000, 'a'))).size() == 1007);

    Response response;
    for (const char *name : {"Content-Length", "transfer-encoding", "Connection", "A b", ""}) {
        response.headers = {{name, "1"}};
        CHECK(!check_response(response).empty());
    }
    response.headers = {{"A", "1\r\nB: 2"}};
    CHECK(!check_response(response).empty());
    response.headers = {{"A", "1"}, {"A", ""}};
    CHECK(check_response(response).empty());
    response.status = 101;
    CHECK(!check_response(response).empty());
}

void expect() {
    Site site;
    const Id client = site.connect();
    site.clients.send(client, "POST / HTTP/1.1\r\nHost: a\r\nExpect: 100-continue\r\nContent-Length: 3\r\n\r\n");
    CHECK(site.read_to(client, "\r\n\r\n") == "HTTP/1.1 100 Continue\r\n\r\n");
    site.clients.send(client, "abc");
    site.read_to(client, "POST / abc");
    site.clients.send(client, "POST / HTTP/1.1\r\nHost: a\r\nExpect: 100-continue\r\nContent-Length: 99999999\r\n\r\n");
    CHECK(status_of(site.read_to(client, "\r\n\r\n")) == 413);
}

void streams() {
    Site site;
    site.handler = [&](Event &event) {
        Response response;
        if (event.request->target == "/size") response.size = 6;
        CHECK(site.runtime.respond(event.peer, response));
        CHECK(!site.runtime.respond(event.peer, response));
        CHECK(site.runtime.send_body(event.peer, "abc"));
        CHECK(site.runtime.send_body(event.peer, "def"));
        if (event.request->target == "/size") CHECK(!site.runtime.send_body(event.peer, "g"));
        if (event.request->target != "/open") CHECK(site.runtime.end_body(event.peer));
    };
    std::string got = site.ask("GET / HTTP/1.1\r\n" + kClose);
    CHECK(has(got, "Transfer-Encoding: chunked") && body_of(got) == "3\r\nabc\r\n3\r\ndef\r\n0\r\n\r\n");
    got = site.ask("GET /size HTTP/1.1\r\n" + kClose);
    CHECK(has(got, "Content-Length: 6\r\n") && body_of(got) == "abcdef");
    got = site.ask("GET / HTTP/1.0\r\n\r\n");
    CHECK(!has(got, "chunked") && body_of(got) == "abcdef");
    got = site.ask("HEAD / HTTP/1.1\r\n" + kClose);
    CHECK(body_of(got).empty());

    // Lua hears that the client left, also if nothing is sent
    const Id client = site.connect();
    site.clients.send(client, "GET /open HTTP/1.1\r\nHost: a\r\n\r\n");
    site.read_to(client, "def\r\n");
    const Id request = site.requests.back().peer;
    site.clients.close(client, true);
    CHECK(site.until([&] { return site.closed.count(request) == 1; }));
    CHECK(!site.closed[request].empty() && !site.runtime.send_body(request, "x"));

    // less than promised
    site.handler = [&](Event &event) {
        Response response;
        response.size = 10;
        site.runtime.respond(event.peer, response);
        site.runtime.send_body(event.peer, "abc");
        site.runtime.end_body(event.peer);
    };
    got = site.ask("GET / HTTP/1.1\r\n" + kClose);
    CHECK(has(site.closed[site.requests.back().peer], "shorter"));
}

void large() {
    Site site;
    std::string body(20 << 20, '\0');
    for (std::size_t i = 0; i < body.size(); ++i) body[i] = static_cast<char>(i * 31 + (i >> 12));
    site.handler = [&](Event &event) { site.answer(event.peer, 200, body); };
    CHECK(body_of(site.ask("GET / HTTP/1.1\r\n" + kClose)) == body);
    // two answers, the second one waits for the first
    const Id client = site.connect();
    site.clients.send(client, "GET / HTTP/1.1\r\nHost: a\r\n\r\nGET / HTTP/1.1\r\nHost: a\r\n\r\n");
    CHECK(site.read(client, 2 * body.size() + 200).size() > 2 * body.size());
}

// A slow client gets everything, it only has to go on.
bool slow_client(std::uint64_t timeout_ms) {
    ServeOptions options;
    options.write_timeout_ms = timeout_ms;
    Site site(options);
    const std::string body(24 << 20, 's');
    site.handler = [&](Event &event) { site.answer(event.peer, 200, body); };
    Runtime slow;
    const Id reader = slow.connect("127.0.0.1", site.port, 5000);
    while (!slow.poll()) nap();
    slow.send(reader, "GET /slow HTTP/1.1\r\nHost: a\r\n\r\n");
    const auto begin = std::chrono::steady_clock::now();
    const auto passed = [&] { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begin).count(); };
    std::size_t got = 0, got_at_end = 0;
    long long end = 0;
    const auto look = [&] {
        if (end != 0 || site.closed.empty()) return;
        end = passed();
        got_at_end = got;
    };
    for (std::size_t allowed = 0; got <= body.size() && passed() < 10000;) {  // the headers count too
        allowed += 1 << 20;
        site.until([&] { look(); return false; }, 40);
        while (got < allowed) {
            const auto event = slow.poll();
            if (!event) break;
            got += event->data.size();
        }
    }
    const long long time = passed();
    site.until([&] { look(); return !site.closed.empty(); }, 1000);
    const std::string reason = site.closed.empty() ? "no end" : site.closed.begin()->second;
    const bool fine = got > body.size() && time > 900 && reason.empty();
    if (!fine) {
        std::printf("  timeout %llu ms: %zu of %zu bytes in %lld ms, the server ended after %lld ms and %zu bytes: '%s'\n", static_cast<unsigned long long>(timeout_ms),
                    got, body.size(), time, end, got_at_end, reason.c_str());
    }
    return fine;
}

void late() {
    ServeOptions options;
    options.header_timeout_ms = 300;
    options.body_timeout_ms = 300;
    options.keep_alive_timeout_ms = 300;
    options.write_timeout_ms = 300;
    Site site(options);
    CHECK(site.ask("").empty());
    CHECK(status_of(site.ask("GET / HT")) == 408);
    CHECK(status_of(site.ask("POST / HTTP/1.1\r\nHost: a\r\nContent-Length: 5\r\n\r\nab")) == 408);
    const std::string kept = site.ask("GET / HTTP/1.1\r\nHost: a\r\n\r\n");
    CHECK(status_of(kept) == 200 && !has(kept, "408"));

    // headers that never end
    const Id client = site.connect();
    const auto start = std::chrono::steady_clock::now();
    site.clients.send(client, "GET / HTTP/1.1\r\n");
    while (!site.sockets[client].ended && std::chrono::steady_clock::now() - start < std::chrono::seconds(3)) {
        site.clients.send(client, "A: b\r\n");
        site.until([] { return false; }, 50);
    }
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(1));

    const bool patient = slow_client(300);
    CHECK(patient);
    if (!patient) slow_client(1000), slow_client(3000);

    // an answer may take long to make, but not to read: nobody polls the client
    Runtime stalled;
    const Id reader = stalled.connect("127.0.0.1", site.port, 5000);
    while (!stalled.poll()) nap();
    site.handler = [&](Event &event) { site.answer(event.peer, 200, std::string(64 << 20, 'a')); };
    stalled.send(reader, "GET /big HTTP/1.1\r\nHost: a\r\n\r\n");
    CHECK(site.until([&] { return !site.requests.empty() && site.closed.count(site.requests.back().peer) == 1 && site.requests.back().request->target == "/big"; }, 8000));
    CHECK(has(site.closed[site.requests.back().peer], "does not take"));
    if (!has(site.closed[site.requests.back().peer], "does not take")) std::printf("  closed with: '%s'\n", site.closed[site.requests.back().peer].c_str());
}

void full() {
    ServeOptions options;
    options.limit = 3;
    Site site(options);
    // idle ones make room, busy ones do not
    std::vector<Id> idle;
    for (int i = 0; i < 6; ++i) {
        idle.push_back(site.connect());
        site.clients.send(idle.back(), "GET / HTTP/1.1\r\nHost: a\r\n\r\n");
        site.read_to(idle.back(), "GET / ");
    }
    CHECK(site.until([&] { return site.sockets[idle[0]].ended && site.sockets[idle[1]].ended && site.sockets[idle[2]].ended; }));
    CHECK(!site.sockets[idle[5]].ended);
    site.handler = [](Event &) {};
    for (int i = 3; i < 6; ++i) site.clients.send(idle[static_cast<std::size_t>(i)], "GET /wait HTTP/1.1\r\nHost: a\r\n\r\n");
    CHECK(site.until([&] { return site.requests.size() == 9; }));
    const Id more = site.connect();
    CHECK(site.until([&] { return site.sockets[more].ended || site.sockets[more].closed; }));
}

void stopping() {
    Site site;
    std::vector<Id> waiting;
    site.handler = [&](Event &event) { waiting.push_back(event.peer); };
    const Id idle = site.connect(), busy = site.connect();
    site.clients.send(busy, "GET / HTTP/1.1\r\nHost: a\r\n\r\n");
    CHECK(site.until([&] { return waiting.size() == 1; }));
    ServeOptions options;
    options.host = "127.0.0.1";
    options.port = site.port;
    CHECK(site.runtime.serve(options).id == 0);  // taken
    site.runtime.close(site.id, false);
    CHECK(site.until([&] { return site.sockets[idle].ended; }));
    // the running one still gets its answer
    CHECK(site.answer(waiting[0], 200, "late"));
    CHECK(has(site.read_to(busy, "late"), "Connection: close"));
    CHECK(site.until([&] { return site.sockets[busy].ended; }));
    CHECK(site.runtime.serve(options).id != 0);

    // everything at once in every state
    for (int i = 0; i < 40; ++i) {
        Runtime server, client;
        ServeOptions any;
        any.host = "127.0.0.1";
        const ListenResult result = server.serve(any);
        for (int k = 0; k < 6; ++k) client.send(client.connect("127.0.0.1", result.port, 1000), "");
        for (int k = 0; k < i % 8; ++k) {
            while (auto event = client.poll()) {
                if (event->type == Type::Connect) client.send(event->id, "GET / HTTP/1.1\r\nHost: a\r\n\r\nGET");
            }
            while (auto event = server.poll()) {
                Response response;
                if (event->peer % 2) response.body = std::string(300000, 'a');
                if (event->type == Type::Request && event->peer % 3) server.respond(event->peer, response);
            }
            nap();
        }
        if (i % 2) server.close(result.id, true);
    }
}

// A frame of a client.
std::string frame(int first, const std::string &payload, bool masked = true) {
    std::string out(1, static_cast<char>(first));
    const int bit = masked ? 128 : 0;
    if (payload.size() < 126) {
        out += static_cast<char>(bit | static_cast<int>(payload.size()));
    } else {
        const int bytes = payload.size() < 65536 ? 2 : 8;
        out += static_cast<char>(bit | (bytes == 2 ? 126 : 127));
        for (int i = bytes - 1; i >= 0; --i) out += static_cast<char>(static_cast<std::uint64_t>(payload.size()) >> (i * 8));
    }
    const char mask[] = {'\x11', '\x7F', '\0', '\xFE'};
    if (masked) out.append(mask, 4);
    for (std::size_t i = 0; i < payload.size(); ++i) out += static_cast<char>(payload[i] ^ (masked ? mask[i & 3] : 0));
    return out;
}

const std::string kUpgrade = "GET /ws HTTP/1.1\r\nHost: a\r\nUpgrade: websocket\r\nConnection: keep-alive, Upgrade\r\nSec-WebSocket-Version: 13\r\n"
                             "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n";

struct SocketSite : Site {
    std::vector<std::string> log;
    std::uint64_t max_size = 100000;
    SocketSite() {
        handler = [this](Event &event) {
            if (!runtime.accept(event.peer, {}, true, max_size)) answer(event.peer, 426, "no");
        };
        other = [this](Event &event) {
            if (event.type == Type::Message) {
                log.push_back((event.binary ? "binary " : "text ") + event.data);
                runtime.send_message(event.id, event.data, event.binary);
            }
            if (event.type == Type::Close) log.push_back("close " + std::to_string(event.port) + " " + event.url + " " + event.data);
        };
    }
    std::string end(const std::string &frames) {
        log.clear();
        const std::string got = ask(kUpgrade + "\r\n" + frames);
        // the client can see the end before this side does
        CHECK(until([&] { return !log.empty() && log.back().compare(0, 6, "close ") == 0; }));
        return log.empty() ? "" : log.back();
    }
};

void sockets() {
    SocketSite site;
    const Id client = site.connect();
    // the first message comes with the request
    site.clients.send(client, kUpgrade + "\r\n" + frame(0x81, "hello"));
    std::string got = site.read_to(client, "hello");
    CHECK(status_of(got) == 101 && has(got, "Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n") && !has(got, "Extensions"));
    CHECK(body_of(got) == frame(0x81, "hello", false));
    const std::string big(70000, 'b');
    for (const char c : frame(0x02, "ab") + frame(0x89, "ping") + frame(0x80, "cd")) site.clients.send(client, std::string(1, c));
    got = site.read(client, 6 + 6);
    CHECK(got == frame(0x8A, "ping", false) + frame(0x82, "abcd", false));
    site.sockets[client].received.clear();
    site.clients.send(client, frame(0x81, big));
    CHECK(site.read(client, big.size() + 10) == frame(0x81, big, false));
    site.sockets[client].received.clear();
    // we close
    CHECK(site.runtime.close_socket(site.requests[0].peer, 4000, "enough"));
    const std::string bye = std::string("\x0F\xA0", 2) + "enough";
    CHECK(site.read(client, bye.size() + 2) == frame(0x88, bye, false));
    site.clients.send(client, frame(0x88, bye));
    CHECK(site.until([&] { return site.sockets[client].ended; }));
    CHECK(site.log.back() == "close 4000 enough ");

    CHECK(site.end(frame(0x88, bye)) == "close 4000 enough ");
    CHECK(site.end(frame(0x88, "")) == "close 1005  ");
    CHECK(has(site.end(frame(0x81, "a", false)), "close 1002  the client sent a frame without a mask"));
    CHECK(has(site.end(frame(0x81, "\xFF")), "close 1007  text that is not UTF-8"));
    CHECK(has(site.end(frame(0x82, std::string(100001, 'a'))), "close 1009 "));
    CHECK(has(site.end(frame(0xC1, "a")), "close 1002 "));
    CHECK(has(site.end(frame(0x83, "a")), "close 1002 "));

    // the connection breaks
    const Id gone = site.connect();
    site.clients.send(gone, kUpgrade + "\r\n");
    site.read_to(gone, "\r\n\r\n");
    site.clients.close(gone, true);
    CHECK(site.until([&] { return has(site.log.back(), "close 1006"); }));

    // not a handshake
    const std::string wrong[] = {
        "GET /ws HTTP/1.1\r\nUpgrade: websocket\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n",
        "GET /ws HTTP/1.1\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 8\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n",
        "GET /ws HTTP/1.1\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\n",
        "POST /ws HTTP/1.1\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n",
        "GET /ws HTTP/1.1\r\nUpgrade: h2c\r\nConnection: Upgrade\r\nHTTP2-Settings: AAA\r\n",
    };
    for (const std::string &text : wrong) CHECK(status_of(site.ask(text + kClose)) == 426);
}

// Our client talks to our server, with and without compression.
void both() {
    SocketSite site;
    site.max_size = 10 << 20;
    for (const bool compression : {false, true}) {
        Runtime runtime;
        HttpRequest request;
        request.url = "ws://127.0.0.1:" + std::to_string(site.port) + "/";
        request.websocket = true;
        request.compression = compression;
        const Id id = runtime.request(request);
        std::string headers, received;
        std::size_t bytes = 0, count = 0;
        int code = 0;
        std::string text;
        for (int i = 0; i < 200000; ++i) text += "word " + std::to_string(i % 1000) + " ";
        const bool done = site.until([&] {
            while (auto event = runtime.poll()) {
                if (event->type == Type::Response) {
                    headers = event->data;
                    for (int i = 0; i < 5; ++i) runtime.send_message(id, text + std::to_string(i), i % 2 != 0);
                }
                if (event->type == Type::Message) {
                    CHECK(event->data == text + std::to_string(count) && event->binary == (count % 2 != 0));
                    ++count;
                    bytes += event->data.size();
                    if (count == 5) runtime.close_socket(id, 1000, "done");
                }
                if (event->type == Type::Close) code = event->port;
            }
            return code != 0;
        }, 20000);
        CHECK(done && count == 5 && code == 1000);
        CHECK(has(headers, "permessage-deflate") == compression);
    }
    ws::Compression chosen;
    CHECK(ws::choose_compression("x, permessage-deflate; server_max_window_bits=10, permessage-deflate; client_max_window_bits", chosen) == "permessage-deflate" && chosen.enabled);
    chosen = {};
    CHECK(ws::choose_compression("permessage-deflate; client_no_context_takeover; server_no_context_takeover", chosen) ==
          "permessage-deflate; client_no_context_takeover; server_no_context_takeover" && !chosen.client_takeover && !chosen.server_takeover);
    chosen = {};
    CHECK(ws::choose_compression("permessage-deflate; unknown", chosen).empty() && !chosen.enabled);
}

int serve() {
    Runtime runtime;
    ServeOptions options;
    options.host = "127.0.0.1";
    const ListenResult result = runtime.serve(options);
    std::printf("%d\n", result.port);
    std::fflush(stdout);
    std::atomic<bool> stop{false};
    std::thread input([&] {
        while (std::getchar() != EOF) {}
        stop = true;
    });
    while (!stop) {
        const auto event = runtime.poll();
        if (!event) {
            nap();
            continue;
        }
        if (event->type == Type::Message) runtime.send_message(event->id, event->data, event->binary);
        if (event->type != Type::Request) continue;
        if (runtime.accept(event->peer, {}, true, 64 << 20)) continue;
        Response response;
        if (event->request->target != "/stream") response.body = event->request->body.empty() ? event->request->target : event->request->body;
        runtime.respond(event->peer, response);
        if (response.body) continue;
        for (int i = 0; i < 100; ++i) runtime.send_body(event->peer, std::string(1000, static_cast<char>('a' + i % 26)));
        runtime.end_body(event->peer);
    }
    input.join();
    return 0;
}

}  // namespace

int main(int argc, char **argv) {
    if (argc > 1 && std::strcmp(argv[1], "--serve") == 0) return serve();
    const std::pair<const char *, void (*)()> tests[] = {
        {"simple", simple}, {"keep_alive", keep_alive}, {"refused", refused}, {"expect", expect}, {"streams", streams}, {"large", large},
        {"late", late}, {"full", full}, {"stopping", stopping}, {"sockets", sockets}, {"both", both},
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

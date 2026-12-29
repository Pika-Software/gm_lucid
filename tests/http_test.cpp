// Tests of the HTTP client without Lua. Usage: http_test [name], or for tests/https.py: http_test --get <url> [option=value]...
#include "../src/core/checksum.hpp"
#include "../src/core/http.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>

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

// Answers with what `reply` makes of a whole request, in an own runtime and thread.
class Server {
public:
    using Reply = std::function<std::string(const std::string &)>;

    // takes the first port that is free, 0 is any
    explicit Server(Reply reply, bool keep_open = false, int first = 0, int last = 0) : reply_(std::move(reply)), keep_open_(keep_open) {
        ListenResult result;
        for (int wanted = first; wanted <= last && result.id == 0; ++wanted) result = runtime_.listen({"127.0.0.1", wanted});
        CHECK(result.id != 0);
        port = result.port;
        thread_ = std::thread([this] { run(); });
    }
    ~Server() {
        stop_ = true;
        thread_.join();
    }

    std::string url(const std::string &path = "/") const { return "http://127.0.0.1:" + std::to_string(port) + path; }

    int port = 0;
    std::atomic<int> connections{0};

private:
    void run() {
        std::map<Id, std::string> inputs;
        while (!stop_) {
            const auto event = runtime_.poll();
            if (!event) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
            if (event->type == Type::Accept) connections += 1;
            if (event->type == Type::Close) inputs.erase(event->id);
            if (event->type != Type::Data) continue;
            std::string &input = inputs[event->id] += event->data;
            const std::size_t end = input.find("\r\n\r\n");
            if (end == std::string::npos) continue;
            std::size_t body = 0;
            if (const std::size_t at = input.find("Content-Length: "); at < end) body = std::stoul(input.substr(at + 16, 20));
            if (input.size() < end + 4 + body) continue;
            const std::string request = std::move(input);
            input.clear();
            runtime_.send(event->id, reply_(request));
            if (!keep_open_) runtime_.close(event->id, false);
        }
    }

    Reply reply_;
    bool keep_open_;
    std::atomic<bool> stop_{false};
    Runtime runtime_;
    std::thread thread_;
};

std::string answer(const std::string &body, const std::string &status = "200 OK", const std::string &headers = "") {
    return "HTTP/1.1 " + status + "\r\nContent-Length: " + std::to_string(body.size()) + "\r\n" + headers + "\r\n" + body;
}

struct Result {
    int status = 0, responses = 0;
    std::string headers, body, url, address, error;
    bool closed = false;
};

Result wait(Runtime &runtime, Id id, int ms = 10000) {
    Result result;
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (!result.closed && std::chrono::steady_clock::now() < end) {
        auto event = runtime.poll();
        if (!event) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            continue;
        }
        if (event->id != id) continue;
        if (event->type == Type::Response) {
            result.responses += 1;
            result.status = event->port;
            result.headers = event->data;
            result.url = event->url;
            result.address = event->address;
        } else if (event->type == Type::Data) {
            CHECK(result.responses == 1);
            result.body += event->data;
        } else if (event->type == Type::Close) {
            result.closed = true;
            result.error = event->data;
        }
    }
    CHECK(result.closed);
    return result;
}

Result get(Runtime &runtime, HttpRequest request) { return wait(runtime, runtime.request(std::move(request))); }

HttpRequest to(const std::string &url) {
    HttpRequest request;
    request.url = url;
    request.headers = {{"Accept-Encoding", "identity"}};  // most tests compare whole requests
    return request;
}

void simple() {
    Server server([](const std::string &request) { return answer(request, "200 OK", "X-Test: a\r\nX-Test: b\r\n"); });
    Runtime runtime;
    const Result result = get(runtime, to(server.url("/a?b=c")));
    CHECK(result.status == 200 && result.error.empty() && result.responses == 1);
    CHECK(result.address == "127.0.0.1" && result.url == server.url("/a?b=c"));
    CHECK(result.headers.find("X-Test: a\r\nX-Test: b\r\n") != std::string::npos);
    // nothing that was not asked for
    CHECK(result.body == "GET /a?b=c HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(server.port) + "\r\nAccept-Encoding: identity\r\n\r\n");
}

void control() {
    Server server([](const std::string &request) { return answer(request); });
    Runtime runtime;
    const std::string port = std::to_string(server.port);
    HttpRequest request = to("http://game.example/x");
    request.headers = {{"User-Agent", "Mozilla/5.0 (dream)"}, {"X-Empty", ""}, {"Range", "bytes=0-"}};
    request.connect = {"game.example:80:127.0.0.1:" + port};
    Result result = get(runtime, std::move(request));
    CHECK(result.body == "GET /x HTTP/1.1\r\nHost: game.example\r\nUser-Agent: Mozilla/5.0 (dream)\r\nX-Empty:\r\nRange: bytes=0-\r\n\r\n");
    CHECK(result.address == "127.0.0.1");

    // the name was pinned for that request only
    result = get(runtime, to("http://game.example:1/x"));
    CHECK(result.status == 0 && !result.error.empty());

    request = to(server.url());
    request.headers = {{"Host", "other.example"}, {"accept-encoding", "br"}};
    CHECK(get(runtime, std::move(request)).body == "GET / HTTP/1.1\r\nHost: other.example\r\naccept-encoding: br\r\n\r\n");
}

void methods() {
    Server server([](const std::string &request) { return request.rfind("HEAD", 0) == 0 ? answer("") : answer(request); });
    Runtime runtime;
    for (const char *method : {"POST", "PUT", "PATCH", "DELETE"}) {
        HttpRequest request = to(server.url());
        request.method = method;
        request.body = std::string("a\0b", 3);
        const Result result = get(runtime, std::move(request));
        CHECK(result.body.rfind(std::string(method) + " / HTTP/1.1\r\n", 0) == 0);
        CHECK(result.body.find("Content-Length: 3\r\n\r\n") != std::string::npos);
        CHECK(result.body.find("Content-Type") == std::string::npos);
        CHECK(result.body.substr(result.body.size() - 3) == std::string("a\0b", 3));
    }
    for (const char *method : {"HEAD", "DELETE", "OPTIONS", "POST"}) {
        HttpRequest request = to(server.url());
        request.method = method;
        const Result result = get(runtime, std::move(request));
        CHECK(result.status == 200 && result.error.empty());
        CHECK(std::strcmp(method, "HEAD") == 0 ? result.body.empty() : result.body.rfind(std::string(method) + " /", 0) == 0);
    }
}

void redirects() {
    Server server([](const std::string &request) {
        if (request.find(" /end ") != std::string::npos) return answer(request);
        if (request.find(" /file ") != std::string::npos) return answer("", "302 Found", "Location: file:///etc/passwd\r\n");
        if (request.find(" /loop ") != std::string::npos) return answer("", "302 Found", "Location: /loop\r\n");
        return answer("moved", "302 Found", "Location: /end\r\n");
    });
    Runtime runtime;
    Result result = get(runtime, to(server.url("/start")));
    CHECK(result.status == 302 && result.body == "moved" && result.responses == 1);

    HttpRequest request = to(server.url("/start"));
    request.redirects = 5;
    request.method = "POST";
    request.body = "x";
    result = get(runtime, std::move(request));
    CHECK(result.status == 200 && result.responses == 1 && result.url == server.url("/end"));
    CHECK(result.body.rfind("GET /end ", 0) == 0);

    for (const char *path : {"/loop", "/file"}) {
        request = to(server.url(path));
        request.redirects = 5;
        result = get(runtime, std::move(request));
        CHECK(!result.error.empty() && result.body.empty());
    }
}

void compressed() {
    const std::string body(3000000, 'x');
    codec::Job job;
    job.data = body;
    job.option = 6;
    const codec::Result deflated = codec::process(job);
    std::string packed("\x1f\x8b\x08\0\0\0\0\0\0\xff", 10);
    packed += deflated.output;
    for (const std::uint32_t value : {~checksum::Crc().update(32, 0x04C11DB7, true, 0xFFFFFFFF, body), static_cast<std::uint32_t>(body.size())}) {
        for (int i = 0; i < 4; ++i) packed += static_cast<char>(value >> (i * 8));
    }
    std::string damaged = packed;
    damaged[damaged.size() / 2] ^= 0x55;

    Server server([&](const std::string &request) {
        const bool wanted = request.find("\r\nAccept-Encoding: gzip, deflate\r\n") != std::string::npos;
        if (request.find(" /raw ") != std::string::npos) CHECK(!wanted);
        else CHECK(wanted);
        if (request.find(" /plain ") != std::string::npos) return answer("plain");
        if (request.find(" /empty ") != std::string::npos) return answer("", "200 OK", "Content-Encoding: gzip\r\n");
        return answer(request.find(" /damaged ") != std::string::npos ? damaged : packed, "200 OK", "Content-Encoding: gzip\r\n");
    });
    Runtime runtime;
    const auto ask = [&](const char *path) {
        HttpRequest request = to(server.url(path));
        if (std::strcmp(path, "/raw") != 0) request.headers.clear();
        return request;
    };
    Result result = get(runtime, ask("/"));
    CHECK(result.error.empty() && result.body == body);
    CHECK(get(runtime, ask("/raw")).body == packed);
    CHECK(get(runtime, ask("/plain")).body == "plain");
    result = get(runtime, ask("/empty"));
    CHECK(result.error.empty() && result.body.empty());
    CHECK(!get(runtime, ask("/damaged")).error.empty());

    // a small answer that gets large
    HttpRequest request = ask("/");
    request.max_size = body.size() - 1;
    result = get(runtime, std::move(request));
    CHECK(result.error.find("larger than") != std::string::npos && result.body.size() < body.size());
    request = ask("/");
    request.max_size = body.size();
    CHECK(get(runtime, std::move(request)).body == body);
}

void refused_input() {
    Runtime runtime;
    std::vector<HttpRequest> bad(8, to("http://127.0.0.1:1/"));
    bad[0].headers = {{"X", "a\r\nY: b"}};
    bad[1].headers = {{"X: a\r\nY", "b"}};
    bad[2].method = "GET / HTTP/1.1\r\nX: y\r\n\r\n";
    bad[3].url = "http://127.0.0.1:1/\r\nX: y";
    bad[4].url = "file:///etc/passwd";
    bad[5].url = "ftp://127.0.0.1/";
    bad[6].url = "";
    bad[7].public_only = true;
    bad[7].proxy = "http://127.0.0.1:1";
    for (const HttpRequest &request : bad) {
        const Result result = get(runtime, request);
        CHECK(!result.error.empty() && result.responses == 0);
        CHECK(result.error.find("connect") == std::string::npos);
    }
}

void failing() {
    Runtime runtime;
    CHECK(!get(runtime, to("http://127.0.0.1:1/")).error.empty());
    Server cut([](const std::string &) { return std::string("HTTP/1.1 200 OK\r\nContent-Length: 100\r\n\r\nabc"); });
    const Result result = get(runtime, to(cut.url()));
    CHECK(result.status == 200 && result.body == "abc" && !result.error.empty());

    Server silent([](const std::string &) { return std::string(); }, true);
    HttpRequest request = to(silent.url());
    request.timeout_ms = 200;
    const auto start = std::chrono::steady_clock::now();
    CHECK(!get(runtime, std::move(request)).error.empty());
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(2));
}

void large() {
    std::string body(24 << 20, '\0');
    for (std::size_t i = 0; i < body.size(); ++i) body[i] = static_cast<char>(i * 31 + (i >> 12));
    Server server([&](const std::string &) { return answer(body); });
    Runtime runtime;
    // nobody polls: the transfer has to wait and to go on
    const Id id = runtime.request(to(server.url()));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const Result result = wait(runtime, id);
    CHECK(result.body == body && result.error.empty());

    HttpRequest request = to(server.url());
    request.max_size = 1000000;
    const Result limited = get(runtime, std::move(request));
    CHECK(limited.error.find("larger") != std::string::npos && limited.body.size() <= 1000000);

    request = to(server.url());
    request.max_size = 0;
    CHECK(get(runtime, std::move(request)).body == body);

    Server echo([](const std::string &input) { return answer(input.substr(input.find("\r\n\r\n") + 4)); });
    request = to(echo.url());
    request.method = "PUT";
    request.body = body;
    CHECK(get(runtime, std::move(request)).body == body);
}

void stream() {
    // the head has to arrive before the body, and cancelling ends it
    Server server([](const std::string &) { return std::string("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\n\r\n"); }, true);
    Runtime runtime;
    const Id id = runtime.request(to(server.url()));
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    std::optional<Event> event;
    while (!event && std::chrono::steady_clock::now() < end) event = runtime.poll();
    CHECK(event && event->type == Type::Response && event->port == 200);
    CHECK(!runtime.send(id, "x"));
    CHECK(runtime.close(id, true));
    CHECK(!runtime.close(id, true));
    const Result result = wait(runtime, id);
    CHECK(result.error.empty() && result.responses == 0);
}

// The body comes piece by piece. The test server reads only bodies with a length, so the chunks go to a bare listener.
void upload() {
    Runtime runtime;
    const auto start = [&](const std::string &url, std::optional<std::uint64_t> size) {
        HttpRequest request = to(url);
        request.method = "POST";
        request.stream = true;
        request.body_size = size;
        return runtime.request(std::move(request));
    };
    std::string body(9 << 20, 'a');
    for (std::size_t i = 0; i < body.size(); ++i) body[i] = static_cast<char>(i * 7 + (i >> 11));

    Server echo([](const std::string &input) { return answer(input.substr(input.find("\r\n\r\n") + 4)); });
    Id id = start(echo.url(), body.size());
    for (std::size_t i = 0; i < body.size(); i += 1 << 20) {
        CHECK(runtime.send_body(id, body.substr(i, 1 << 20)));
        if (i < 3 << 20) std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK(!runtime.send_body(id, "x"));  // more than was announced
    CHECK(runtime.end_body(id) && !runtime.end_body(id) && !runtime.send_body(id, ""));
    Result result = wait(runtime, id);
    CHECK(result.error.empty() && result.status == 200 && result.body == body);

    // without a size
    Runtime server;
    const ListenResult listener = server.listen({"127.0.0.1", 0});
    id = start("http://127.0.0.1:" + std::to_string(listener.port) + "/", std::nullopt);
    std::string input;
    Id peer = 0;
    const auto receive = [&](const std::string &until) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (input.find(until) == std::string::npos && std::chrono::steady_clock::now() < end) {
            const auto event = server.poll();
            if (!event) std::this_thread::sleep_for(std::chrono::milliseconds(1));
            else if (event->type == Type::Accept) peer = event->peer;
            else if (event->type == Type::Data) input += event->data;
        }
        CHECK(input.find(until) != std::string::npos);
    };
    receive("\r\n\r\n");
    CHECK(input.find("Transfer-Encoding: chunked\r\n") != std::string::npos && input.find("Expect") == std::string::npos);
    CHECK(runtime.send_body(id, "one"));
    receive("3\r\none\r\n");  // at once, not at the end
    CHECK(runtime.unsent(id) == 0u);
    CHECK(runtime.send_body(id, "three"));
    receive("5\r\nthree\r\n");
    CHECK(runtime.end_body(id));
    receive("\r\n0\r\n\r\n");
    server.send(peer, answer("done"));
    result = wait(runtime, id);
    CHECK(result.error.empty() && result.body == "done");

    // the body is shorter than it should be, never ends, or nobody wants it
    id = start(echo.url(), 10);
    runtime.send_body(id, "short");
    runtime.end_body(id);
    CHECK(!wait(runtime, id).error.empty());
    id = start(echo.url(), std::nullopt);
    runtime.send_body(id, "x");
    CHECK(runtime.close(id, true) && !runtime.send_body(id, "x"));
    CHECK(wait(runtime, id).closed);
    id = start("http://127.0.0.1:1/", std::nullopt);
    runtime.send_body(id, body);
    CHECK(!wait(runtime, id).error.empty() && !runtime.send_body(id, "x"));

    Server early([](const std::string &) { return answer("no", "413 Payload Too Large"); });
    id = start(early.url(), std::nullopt);
    result = wait(runtime, id);
    CHECK(result.status == 413 && result.body == "no");

    for (const char *method : {"GET", "HEAD"}) {
        HttpRequest request = to(echo.url());
        request.method = method;
        request.stream = true;
        CHECK(!get(runtime, std::move(request)).error.empty());
    }
    id = runtime.request(to(echo.url()));
    CHECK(!runtime.send_body(id, "x") && !runtime.end_body(id));
    wait(runtime, id);
}

// Lua can stop the body for a while.
void pause() {
    const std::string body(20 << 20, 'p');
    Server server([&](const std::string &) { return answer(body); });
    Runtime runtime;
    const Id id = runtime.request(to(server.url()));
    CHECK(runtime.pause(id, true));
    std::size_t size = 0;
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
    while (std::chrono::steady_clock::now() < end) {
        const auto event = runtime.poll();
        if (event && event->type == Type::Data) size += event->data.size();
    }
    CHECK(size < 1 << 20);
    CHECK(runtime.pause(id, false));
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    bool closed = false;
    while (!closed && std::chrono::steady_clock::now() < limit) {
        const auto event = runtime.poll();
        if (event && event->type == Type::Data) size += event->data.size();
        if (event && event->type == Type::Close) closed = event->data.empty();
    }
    CHECK(closed && size == body.size());
    CHECK(!runtime.pause(id, true));
}

void many() {
    Server server([](const std::string &request) { return answer(request.substr(4, request.find(' ', 4) - 4)); }, true);
    Runtime runtime;
    std::map<Id, std::string> open, bodies;
    for (int i = 0; i < 500; ++i) {
        const std::string path = "/" + std::to_string(i);
        open[runtime.request(to(server.url(path)))] = path;
    }
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (!open.empty() && std::chrono::steady_clock::now() < end) {
        const auto event = runtime.poll();
        if (!event) continue;
        if (event->type == Type::Data) bodies[event->id] += event->data;
        if (event->type == Type::Close) {
            CHECK(event->data.empty() && bodies[event->id] == open[event->id]);
            open.erase(event->id);
        }
    }
    CHECK(open.empty());
    CHECK(server.connections <= 16);  // reused
}

bool allowed(const char *text) {
    sockaddr_storage address{};
    if (uv_ip4_addr(text, 1, reinterpret_cast<sockaddr_in *>(&address)) != 0) {
        CHECK(uv_ip6_addr(text, 1, reinterpret_cast<sockaddr_in6 *>(&address)) == 0);
    }
    return is_public(reinterpret_cast<const sockaddr *>(&address));
}

void addresses() {
    for (const char *text : {"0.0.0.0", "10.0.0.1", "100.64.0.1", "100.127.255.255", "127.0.0.1", "127.9.9.9", "169.254.169.254",
                             "172.16.0.1", "172.31.255.255", "192.168.1.1", "192.0.2.1", "198.18.0.1", "198.19.255.255", "203.0.113.1",
                             "224.0.0.1", "255.255.255.255", "::", "::1", "::ffff:127.0.0.1", "::ffff:8.8.8.8", "::127.0.0.1",
                             "64:ff9b::7f00:1", "64:ff9b:1::1", "2002:7f00:1::", "2002:c0a8:101::1", "2001::1", "2001:db8::1", "3fff::1",
                             "fc00::1", "fd12::1", "fe80::1", "ff02::1"}) {
        if (allowed(text)) std::printf("  %s is not public\n", text), ++failures;
    }
    for (const char *text : {"1.1.1.1", "8.8.8.8", "9.255.255.255", "11.0.0.0", "100.63.255.255", "100.128.0.0", "126.0.0.1", "128.0.0.1",
                             "172.15.0.1", "172.32.0.1", "192.167.1.1", "192.169.1.1", "198.17.0.1", "198.20.0.1", "223.255.255.255",
                             "2606:4700:4700::1111", "2a00:1450::1", "64:ff9b::808:808", "2002:808:808::1"}) {
        if (!allowed(text)) std::printf("  %s is public\n", text), ++failures;
    }
}

void public_only() {
    Server server([](const std::string &) { return answer("secret"); }, true);
    Runtime runtime;
    // an open connection to the same place must not help
    CHECK(get(runtime, to(server.url())).body == "secret");
    const std::string port = std::to_string(server.port);
    std::vector<HttpRequest> requests = {to(server.url()), to("http://localhost:" + port + "/"), to("http://2130706433:" + port + "/"),
                                         to("http://[::ffff:127.0.0.1]:" + port + "/"), to("http://0.0.0.0:" + port + "/"), to("http://game.example/")};
    requests.back().connect = {"game.example:80:127.0.0.1:" + port};
    for (HttpRequest &request : requests) {
        request.public_only = true;
        const Result result = get(runtime, request);
        CHECK(result.error == "the address is not public" && result.responses == 0);
    }
    CHECK(server.connections == 1);
}

sockaddr_storage address_of(const char *text, int port) {
    sockaddr_storage out{};
    if (uv_ip4_addr(text, port, reinterpret_cast<sockaddr_in *>(&out)) != 0) CHECK(uv_ip6_addr(text, port, reinterpret_cast<sockaddr_in6 *>(&out)) == 0);
    return out;
}

// What a client may connect to.
void allowed_addresses() {
    const std::vector<Interface> own = {
        {address_of("127.0.0.1", 0), address_of("255.0.0.0", 0)},           {address_of("192.168.1.5", 0), address_of("255.255.255.0", 0)},
        {address_of("93.184.216.34", 0), address_of("255.255.255.0", 0)},   {address_of("::1", 0), address_of("ffff:ffff:ffff:ffff:ffff:ffff:ffff:ffff", 0)},
        {address_of("2a00:1450:1:2::5", 0), address_of("ffff:ffff:ffff:ffff::", 0)}, {address_of("2a00:9999::1", 0), address_of("::", 0)},
    };
    const auto allowed = [&](const char *ip, int port) {
        const sockaddr_storage address = address_of(ip, port);
        return is_allowed(reinterpret_cast<const sockaddr *>(&address), own);
    };
    // this computer by whatever name, and the home network
    for (const char *ip : {"127.0.0.1", "127.8.9.1", "::1", "93.184.216.34", "2a00:1450:1:2::5", "2a00:9999::1", "192.168.1.1", "192.168.1.5",
                           "10.0.0.1", "10.255.255.255", "172.16.0.1", "172.31.255.255", "169.254.1.1", "100.64.0.1", "100.127.255.255", "fe80::1",
                           "febf::1", "fd00::1", "fc00::1", "2a00:1450:1:2::6", "2a00:1450:1:2:ffff::1"}) {
        for (const int port : {27005, 27015, 27016, 27030, 27080, 27099}) CHECK(allowed(ip, port));
        for (const int port : {0, 22, 80, 443, 3306, 8080, 27004, 27006, 27014, 27031, 27036, 27037, 27060, 27079, 27100, 65535}) CHECK(!allowed(ip, port));
    }
    // what is neither, on no port
    for (const char *ip : {"0.0.0.0", "255.255.255.255", "224.0.0.1", "192.0.2.1", "::", "::ffff:127.0.0.1", "::ffff:192.168.1.1", "fec0::1", "ff02::1",
                           "64:ff9b::7f00:1"}) {
        for (const int port : {80, 27015, 27080}) CHECK(!allowed(ip, port));
    }
    for (const char *ip : {"1.1.1.1", "93.184.216.35", "2606:4700:4700::1111", "2a00:1450:1:3::5"}) {
        for (const int port : {80, 443, 27015, 5000}) CHECK(allowed(ip, port));
    }
}

void restricted() {
    std::string target;
    const auto reply = [&](const std::string &request) {
        if (request.find("GET /go ") == 0) return answer("", "302 Found", "Location: " + target + "\r\n");
        return answer("game");
    };
    Server game(reply, false, 27080, 27099);
    Server secret([](const std::string &) { return answer("secret"); });
    const std::string game_port = std::to_string(game.port), secret_port = std::to_string(secret.port);
    Runtime runtime;
    Limits limits;
    limits.network = true;
    runtime.set_limits(limits);

    CHECK(get(runtime, to(game.url())).body == "game");
    CHECK(get(runtime, to("http://localhost:" + game_port + "/")).body == "game");
    const auto refused = [&](HttpRequest request, const char *part) {
        request.redirects = 5;
        const Result result = get(runtime, std::move(request));
        CHECK(result.error.find(part) != std::string::npos && result.body.empty());
    };
    refused(to(secret.url()), "27080-27099");
    refused(to("http://localhost:" + secret_port + "/"), "not public");
    refused(to("http://2130706433:" + secret_port + "/"), "not public");
    refused(to("http://[::ffff:127.0.0.1]:" + game_port + "/"), "not public");
    refused(to("http://0.0.0.0:" + game_port + "/"), "not public");
    refused(to("http://192.168.0.1:27014/"), "not public");
    // from an allowed port to another one
    for (const std::string &url : {secret.url(), "http://localhost:" + secret_port + "/", std::string("http://10.0.0.1/")}) {
        target = url;
        refused(to(game.url("/go")), "not public");
    }
    target = game.url("/end");
    HttpRequest request = to(game.url("/go"));
    request.redirects = 1;
    CHECK(get(runtime, request).body == "game");
    // Lua can ask for less, never for more
    request = to(game.url());
    request.public_only = true;
    CHECK(get(runtime, request).error == "the address is not public");
    request = to("http://a.example/");
    request.connect = {"a.example:80:127.0.0.1:" + game_port};
    refused(request, "can't choose the address");
    request = to(game.url());
    request.proxy = secret.url();
    refused(request, "can't use a proxy");
    request = to(game.url());
    request.dns = "127.0.0.1:" + game_port;
    refused(request, "can't choose DNS servers");
    request = to("ws://127.0.0.1:" + secret_port + "/");
    request.websocket = true;
    refused(request, "not public");
    CHECK(secret.connections == 0);

    // a flood ends with an error, then everything goes on
    Server silent([](const std::string &) { return std::string(); }, true, 27080, 27099);
    std::vector<Id> ids;
    for (std::size_t i = 0; i < Http::kMaxRestricted + 50; ++i) ids.push_back(runtime.request(to(silent.url())));
    int too_many = 0;
    for (std::size_t i = Http::kMaxRestricted; i < ids.size(); ++i) too_many += wait(runtime, ids[i]).error == "too many requests at once";
    CHECK(too_many == 50);
    for (std::size_t i = 0; i < Http::kMaxRestricted; ++i) runtime.close(ids[i], true);
    CHECK(get(runtime, to(game.url())).body == "game");
}

void shutdown() {
    Server server([](const std::string &) { return std::string("HTTP/1.1 200 OK\r\nContent-Length: 9\r\n\r\nabc"); }, true);
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 30; ++i) {
        Runtime other;
        Runtime runtime;
        for (int j = 0; j < 8; ++j) {
            HttpRequest request = to(j % 2 ? server.url() : "http://lucid.invalid/");
            request.public_only = j % 3 == 0;
            runtime.request(request);
            other.request(request);
        }
        if (i % 3) std::this_thread::sleep_for(std::chrono::milliseconds(i % 3 * 3));
    }
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(5));
}

int fetch(int argc, char **argv) {
    int count = 1;            // the same request so many times at once, only the last answer is printed
    std::size_t upload = 0;   // bytes of a body in parts
    bool print_size = false;  // instead of the body
    HttpRequest request = to(argv[2]);
    request.timeout_ms = 8000;
    for (int i = 3; i < argc; ++i) {
        const std::string option = argv[i];
        const std::string name = option.substr(0, option.find('=')), value = option.substr(option.find('=') + 1);
        if (name == "ca") {
            std::ostringstream text;
            text << std::ifstream(value).rdbuf();
            request.ca = text.str();
        } else if (name == "dns") request.dns = value;
        else if (name == "connect") request.connect.push_back(value);
        else if (name == "public") request.public_only = true;
        else if (name == "redirects") request.redirects = std::stoi(value);
        else if (name == "http1") request.http1 = true;
        else if (name == "count") count = std::stoi(value);
        else if (name == "upload") upload = std::stoul(value);
        else if (name == "size") print_size = true;
    }
    Runtime runtime;
    Result result;
    if (upload != 0) {
        request.method = "POST";
        request.stream = true;
        const Id id = runtime.request(std::move(request));
        for (std::size_t sent = 0; sent < upload; sent += 100000) runtime.send_body(id, std::string(std::min<std::size_t>(100000, upload - sent), 'u'));
        runtime.end_body(id);
        result = wait(runtime, id);
    } else {
        std::map<Id, Result> results;
        for (int i = 0; i < count; ++i) results.emplace(runtime.request(request), Result());
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        for (int left = count; left > 0 && std::chrono::steady_clock::now() < end;) {
            const auto event = runtime.poll();
            if (!event) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
            Result &one = results[event->id];
            if (event->type == Type::Response) one.status = event->port, one.address = event->address;
            else if (event->type == Type::Data) one.body += event->data;
            else if (event->type == Type::Close) one.error = event->data, --left;
            if (event->type == Type::Close && (left == 0 || one.status != 200)) result = one;
            if (event->type == Type::Close && one.status != 200) break;
        }
    }
    if (print_size) result.body = std::to_string(result.body.size());
    std::printf("%d|%s|%s|%s\n", result.status, result.address.c_str(), result.error.c_str(), result.body.substr(0, 200).c_str());
    return failures;
}

}  // namespace

int main(int argc, char **argv) {
    if (argc > 2 && std::strcmp(argv[1], "--get") == 0) return fetch(argc, argv);
    const std::pair<const char *, void (*)()> tests[] = {
        {"simple", simple}, {"control", control}, {"methods", methods}, {"redirects", redirects}, {"compressed", compressed}, {"refused_input", refused_input},
        {"failing", failing}, {"large", large}, {"stream", stream}, {"upload", upload}, {"pause", pause}, {"many", many}, {"addresses", addresses},
        {"public_only", public_only}, {"allowed_addresses", allowed_addresses}, {"restricted", restricted}, {"shutdown", shutdown},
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

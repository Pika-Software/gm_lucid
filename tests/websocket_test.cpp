// Tests of the WebSocket client without Lua. Usage: websocket_test [name], or for tests/websocket.py:
// websocket_test --echo <url> [option=value]... sends every message back until the server closes.
#include "../src/core/http.hpp"
#include "../src/core/text.hpp"
#include "../src/core/websocket.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <random>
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

// A frame of a server.
std::string frame(int first, const std::string &payload) {
    std::string out(1, static_cast<char>(first));
    if (payload.size() < 126) {
        out += static_cast<char>(payload.size());
    } else {
        const int bytes = payload.size() < 65536 ? 2 : 8;
        out += static_cast<char>(bytes == 2 ? 126 : 127);
        for (int i = bytes - 1; i >= 0; --i) out += static_cast<char>(static_cast<std::uint64_t>(payload.size()) >> (i * 8));
    }
    return out + payload;
}

struct Parsed {
    int first = 0;
    std::string payload;
    std::size_t size = 0;
};

// A frame of a client.
bool parse(const std::string &data, Parsed &out) {
    if (data.size() < 6) return false;
    const auto at = [&](std::size_t i) { return static_cast<std::uint8_t>(data[i]); };
    CHECK((at(1) & 128) != 0);
    std::uint64_t size = at(1) & 127;
    std::size_t head = 2;
    if (size >= 126) {
        const std::size_t bytes = size == 126 ? 2 : 8;
        if (data.size() < 2 + bytes + 4) return false;
        size = 0;
        for (std::size_t i = 0; i < bytes; ++i) size = size << 8 | at(2 + i);
        head += bytes;
    }
    if (data.size() < head + 4 + size) return false;
    out.first = at(0);
    out.payload = data.substr(head + 4, size);
    for (std::size_t i = 0; i < size; ++i) out.payload[i] ^= data[head + (i & 3)];
    out.size = head + 4 + size;
    return true;
}

// What a decoder makes of the data, as text.
struct Log {
    std::string text;
    int code = 0;
};

Log decode(const std::string &data, std::size_t step, const ws::Compression *compression = nullptr, std::uint64_t max_size = 1 << 20) {
    Log log;
    ws::Decoder decoder({[&](std::string message, bool binary) { log.text += (binary ? "B:" : "T:") + message + ";"; },
                         [&](ws::Op op, std::string_view payload) { log.text += std::to_string(static_cast<int>(op)) + ":" + std::string(payload) + ";"; }},
                        max_size);
    if (compression != nullptr) CHECK(decoder.compress(*compression));
    for (std::size_t i = 0; i < data.size(); i += step) {
        if (!decoder.feed(std::string_view(data).substr(i, step))) break;
    }
    log.code = decoder.code();
    return log;
}

void handshake() {
    CHECK(ws::accept_of("dGhlIHNhbXBsZSBub25jZQ==") == "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=");  // of RFC 6455
    CHECK(ws::make_key().size() == 24 && ws::make_key() != ws::make_key());

    const std::string good = "HTTP/1.1 101 x\r\nupgrade: WebSocket\r\nConnection: keep-alive, Upgrade\r\nSec-WebSocket-Accept: " + ws::accept_of("k") + "\r\n";
    const auto check = [&](const std::string &more, bool offered, ws::Compression &compression) {
        compression = {};
        return ws::check_answer(good + more, "k", "chat, game", offered, compression);
    };
    ws::Compression c;
    CHECK(check("", false, c).empty() && !c.enabled);
    CHECK(check("Sec-WebSocket-Protocol: game\r\n", false, c).empty());
    CHECK(!check("Sec-WebSocket-Protocol: other\r\n", false, c).empty());
    CHECK(!check("Sec-WebSocket-Extensions: permessage-deflate\r\n", false, c).empty());
    CHECK(check("Sec-WebSocket-Extensions: permessage-deflate; server_no_context_takeover; server_max_window_bits=10\r\n", true, c).empty());
    CHECK(c.enabled && !c.server_takeover && c.client_takeover);
    CHECK(!check("Sec-WebSocket-Extensions: permessage-deflate; client_max_window_bits=9\r\n", true, c).empty());
    CHECK(!check("Sec-WebSocket-Extensions: permessage-deflate, permessage-deflate\r\n", true, c).empty());
    CHECK(!ws::check_answer(good, "other", "", false, c).empty());
    CHECK(!ws::check_answer("HTTP/1.1 101 x\r\n", "k", "", false, c).empty());
}

void frames() {
    const std::string data = frame(0x81, "hello") + frame(0x02, "a") + frame(0x89, "ping") + frame(0x00, "") + frame(0x80, "b") + frame(0x81, "") +
                             frame(0x82, std::string(300, 'x')) + frame(0x82, std::string(70000, 'y')) + frame(0x88, ws::write_close(1000, "bye")) + "rest";
    const std::string wanted = "T:hello;9:ping;B:ab;T:;B:" + std::string(300, 'x') + ";B:" + std::string(70000, 'y') + ";8:\x03\xE8" "bye;";
    for (const std::size_t step : {1, 2, 3, 7, 125, 100000}) {
        const Log log = decode(data, step);
        CHECK(log.text == wanted && log.code == 0);
    }
    const auto code = [](const std::string &bytes) { return decode(bytes, 100000).code; };
    CHECK(code(frame(0xC1, "a")) == 1002);                              // compressed without agreement
    CHECK(code(frame(0x91, "a")) == 1002);                              // reserved bit
    CHECK(code(frame(0x83, "a")) == 1002);                              // unknown type
    CHECK(code(frame(0x80, "a")) == 1002);                              // continuation of nothing
    CHECK(code(frame(0x01, "a") + frame(0x81, "a")) == 1002);
    CHECK(code(frame(0x09, "a")) == 1002);                              // a part of a ping
    CHECK(code(frame(0x89, std::string(126, 'a'))) == 1002);
    CHECK(code(std::string("\x81\x81" "1234a", 7)) == 1002);            // masked
    CHECK(code(std::string("\x81\x7E\x00\x05hello", 9)) == 1002);       // longer length than needed
    CHECK(code(std::string("\x82\x7F\xFF\xFF\xFF\xFF\xFF\xFF\xFF\xFF", 10)) == 1002);
    CHECK(code(std::string("\x82\x7F\x00\x00\x00\x00\x7F\xFF\xFF\xFF", 10)) == 1009);
    CHECK(code(frame(0x88, "a")) == 1002);
    CHECK(code(frame(0x88, "\x03\xED")) == 1002);                       // 1005 is never sent
    CHECK(code(frame(0x81, "\xC3\x28")) == 1007);
    CHECK(code(frame(0x01, "\xE2\x82") + frame(0x80, "\xAC")) == 0);     // a character in two frames
    CHECK(decode(frame(0x02, std::string(60, 'a')) + frame(0x80, std::string(60, 'a')), 1000, nullptr, 100).code == 1009);
    CHECK(decode(frame(0x82, std::string(100, 'a')), 1000, nullptr, 100).code == 0);
}

void utf8() {
    for (const char *good : {"", "plain ascii text", "\xC2\x80", "\xDF\xBF", "\xE0\xA0\x80", "\xED\x9F\xBF", "\xEE\x80\x80", "\xF0\x90\x80\x80", "\xF4\x8F\xBF\xBF", "12345678\xE2\x82\xAC"}) CHECK(is_utf8(good));
    for (const char *bad : {"\x80", "\xC0\x80", "\xC1\xBF", "\xC2", "\xE0\x80\x80", "\xED\xA0\x80", "\xF0\x80\x80\x80", "\xF4\x90\x80\x80", "\xF5\x80\x80\x80", "\xE2\x82", "1234567\xFF"}) CHECK(!is_utf8(bad));
    CHECK(ws::write_close(1000, std::string(122, 'a') + "\xC3\xA9").size() == 2 + 122);  // cut in front of the character
    CHECK(ws::write_close(1005, "a").empty());
}

void compression() {
    std::mt19937 random(1);
    for (const bool takeover : {true, false}) {
        const ws::Compression agreed{true, takeover, takeover};
        ws::Encoder encoder;
        CHECK(encoder.compress(agreed));
        std::string stream, wanted;
        std::vector<std::size_t> sizes;
        for (int i = 0; i < 40; ++i) {
            std::string message;
            const std::size_t size = i == 0 ? 0 : random() % (i % 10 == 0 ? 300000 : 2000);
            for (std::size_t k = 0; k < size; ++k) message += i % 4 == 3 ? static_cast<char>(random()) : "abcd e\n"[random() % 7];
            Parsed parsed;
            const std::string bytes = encoder.message(message, true);
            CHECK(parse(bytes, parsed) && parsed.size == bytes.size());
            stream += frame(parsed.first, parsed.payload);
            wanted += "B:" + message + ";";
            sizes.push_back(bytes.size());
        }
        CHECK(stream.size() < wanted.size() * 3 / 4);
        for (const std::size_t step : {1000, 1 << 22}) {
            const Log log = decode(stream, step, &agreed);
            CHECK(log.code == 0 && log.text == wanted);
        }
    }
    // a bomb stops at the limit
    const ws::Compression agreed{true, true, true};
    ws::Encoder encoder;
    CHECK(encoder.compress(agreed));
    Parsed parsed;
    CHECK(parse(encoder.message(std::string(1 << 24, 'a'), true), parsed));
    CHECK(parsed.payload.size() < 40000);
    CHECK(decode(frame(parsed.first, parsed.payload), 1 << 20, &agreed).code == 1009);
    CHECK(decode(frame(0xC2, "\xFF\xFF\xFF\xFF"), 100, &agreed).code == 1007);
}

// Any bytes: no crash, and the same result for any size of the pieces.
void random_input() {
    std::mt19937 random(7);
    const ws::Compression agreed{true, true, true};
    for (int round = 0; round < 20000; ++round) {
        std::string data;
        for (int i = 0; i < 4; ++i) {
            static const int firsts[] = {0x81, 0x82, 0x01, 0x02, 0x00, 0x80, 0x89, 0x8A, 0xC1, 0xC2, 0x88};
            std::string payload;
            for (std::size_t k = random() % 200; k > 0; --k) payload += static_cast<char>(random() % 3 != 0 ? 'a' + random() % 26 : random());
            data += frame(firsts[random() % 11], payload);
        }
        for (int i = 0; i < 2; ++i) data[random() % data.size()] = static_cast<char>(random());
        const Log whole = decode(data, data.size(), &agreed, 1000), pieces = decode(data, 1 + random() % 20, &agreed, 1000);
        CHECK(whole.text == pieces.text && whole.code == pieces.code);
    }
}

// Accepts one connection, `answer` makes the handshake, then everything goes to `talk`.
class Server {
public:
    using Talk = std::function<void(Server &server, const Parsed &frame)>;

    Server(Talk talk, std::string first, std::function<std::string(std::string)> answer = {}) : talk_(std::move(talk)), first_(std::move(first)), answer_(std::move(answer)) {
        const ListenResult result = runtime_.listen({"127.0.0.1", 0});
        CHECK(result.id != 0);
        port = result.port;
        thread_ = std::thread([this] { run(); });
    }
    ~Server() {
        stop_ = true;
        thread_.join();
    }
    std::string url() const { return "ws://127.0.0.1:" + std::to_string(port) + "/path?a=b"; }
    void send(const std::string &data) { runtime_.send(peer_, data); }
    void close() { runtime_.close(peer_, false); }

    int port = 0;
    std::string request;  // read it after the end

private:
    void run() {
        std::string input;
        bool open = false;
        while (!stop_) {
            const auto event = runtime_.poll();
            if (!event) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
            if (event->type == Type::Accept) peer_ = event->peer;
            if (event->type != Type::Data) continue;
            input += event->data;
            if (!open) {
                const std::size_t end = input.find("\r\n\r\n");
                if (end == std::string::npos) continue;
                request = input.substr(0, end + 4);
                input.erase(0, end + 4);
                open = true;
                const std::size_t at = request.find("Sec-WebSocket-Key: ") + 19;
                const std::string accept = ws::accept_of(request.substr(at, request.find("\r\n", at) - at));
                send(answer_ ? answer_(accept) : "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " + accept + "\r\n\r\n" + first_);
            }
            for (Parsed parsed; parse(input, parsed); input.erase(0, parsed.size)) talk_(*this, parsed);
        }
    }

    Talk talk_;
    std::string first_;
    std::function<std::string(std::string)> answer_;
    std::atomic<bool> stop_{false};
    Id peer_ = 0;
    Runtime runtime_;
    std::thread thread_;
};

struct Result {
    int status = 0, code = 0, messages = 0;
    std::string log, error, reason, headers;
    bool closed = false;
};

HttpRequest to(const std::string &url) {
    HttpRequest request;
    request.url = url;
    request.websocket = true;
    return request;
}

Result wait(Runtime &runtime, Id id, const std::function<void(const Event &)> &on_event = {}, int ms = 15000) {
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
            result.status = event->port;
            result.headers = event->data;
        } else if (event->type == Type::Message) {
            CHECK(result.status == 101);
            result.messages += 1;
            if (result.log.size() < 10000) result.log += (event->binary ? "B:" : "T:") + event->data.substr(0, 1000) + ";";
        } else if (event->type == Type::Close) {
            result.closed = true;
            result.code = event->port;
            result.error = event->data;
            result.reason = event->url;
        }
        if (on_event) on_event(*event);
    }
    CHECK(result.closed);
    return result;
}

double seconds_of(const std::function<void()> &body) {
    const auto start = std::chrono::steady_clock::now();
    body();
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

void talk() {
    std::string seen;
    {
        // the first messages come with the handshake
        Server server([&](Server &self, const Parsed &frame_) {
            seen += std::to_string(frame_.first) + ":" + frame_.payload.substr(0, 100) + ";";
            if (frame_.first == 0x81 && frame_.payload == "last") self.send(frame(0x88, ws::write_close(4001, "enough")));
            if (frame_.first == 0x88) self.close();
        }, frame(0x81, "first") + frame(0x89, "are you there") + frame(0x82, "second"));
        Runtime runtime;
        HttpRequest request = to(server.url());
        request.headers = {{"User-Agent", "lucid test"}, {"Cookie", "a=b"}};
        const Id id = runtime.request(request);
        CHECK(!runtime.send_message(id, "too early", false));
        Result result;
        const double seconds = seconds_of([&] {
            result = wait(runtime, id, [&](const Event &event) {
                if (event.type != Type::Message || event.data != "second") return;
                CHECK(runtime.send_message(id, "answer", true));
                CHECK(runtime.send_message(id, "", false));
                CHECK(runtime.send_message(id, "last", false));
            });
        });
        CHECK(seconds < 1);
        CHECK(result.log == "T:first;B:second;" && result.code == 4001 && result.reason == "enough" && result.error.empty());
        CHECK(!runtime.send_message(id, "too late", false));
        const std::string &sent = server.request;
        CHECK(sent.rfind("GET /path?a=b HTTP/1.1\r\n", 0) == 0);
        CHECK(sent.find("User-Agent: lucid test\r\n") != std::string::npos && sent.find("Cookie: a=b\r\n") != std::string::npos);
        for (const char *none : {"Accept:", "Expect", "Content-", "Transfer-", "Accept-Encoding", "Extensions"}) CHECK(sent.find(none) == std::string::npos);
    }
    CHECK(seen == "138:are you there;130:answer;129:;129:last;136:\x0F\xA1;");
}

void closing() {
    std::string seen;
    {
        Server server([&](Server &self, const Parsed &frame_) {
            seen += std::to_string(frame_.first) + ":" + frame_.payload + ";";
            if (frame_.first != 0x88) return;
            self.send(frame(0x81, "late") + frame(0x88, frame_.payload));  // still open for messages
            self.close();
        }, "");
        Runtime runtime;
        const Id id = runtime.request(to(server.url()));
        const Result result = wait(runtime, id, [&](const Event &event) {
            if (event.type != Type::Response) return;
            CHECK(runtime.send_message(id, "queued", false));
            CHECK(runtime.close_socket(id, 1000, "bye"));
            runtime.send_message(id, "never", false);
        });
        CHECK(result.log == "T:late;" && result.code == 1000 && result.reason == "bye" && result.error.empty());
    }
    CHECK(seen == "129:queued;136:\x03\xE8" "bye;");

    const auto ends = [](Server::Talk talk_, const std::string &first, bool abort = false) {
        Server server(std::move(talk_), first);
        Runtime runtime;
        const Id id = runtime.request(to(server.url()));
        return wait(runtime, id, [&](const Event &event) {
            if (event.type == Type::Response && abort) CHECK(runtime.close(id, true));
            if (event.type == Type::Message) runtime.send_message(id, "x", false);
        });
    };
    Result result = ends([](Server &self, const Parsed &) { self.close(); }, frame(0x81, "a"));
    CHECK(result.code == 1006 && !result.error.empty());
    result = ends({}, "", true);
    CHECK(result.code == 0 && result.error.empty());
    int code = 0;
    // the server never ends the connection
    const double seconds = seconds_of([&] {
        result = ends([&](Server &, const Parsed &frame_) { code = ws::read_close(frame_.payload).code; }, frame(0x83, "a"));
    });
    CHECK(result.code == 1002 && code == 1002 && result.error == "unknown type of a frame" && seconds < 4);
    result = ends([](Server &, const Parsed &) {}, frame(0x88, ""));
    CHECK(result.code == 1005 && result.error.empty());
}

void refused() {
    Runtime runtime;
    const auto get = [&](std::function<std::string(std::string)> answer) {
        Server server([](Server &, const Parsed &) {}, "", std::move(answer));
        HttpRequest request = to(server.url());
        request.connect_timeout_ms = 500;
        return wait(runtime, runtime.request(request));
    };
    Result result = get([](std::string) { return "HTTP/1.1 403 Forbidden\r\nContent-Length: 2\r\n\r\nno"; });
    CHECK(result.status == 0 && result.code == 1006 && result.error.find("403") != std::string::npos);
    result = get([](std::string) { return "HTTP/1.1 302 Found\r\nLocation: http://127.0.0.1:1/\r\nContent-Length: 0\r\n\r\n"; });
    CHECK(result.status == 0 && result.error.find("302") != std::string::npos);
    result = get([](std::string) { return "HTTP/1.1 101 x\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: AAAA\r\n\r\n"; });
    CHECK(result.status == 0 && result.code == 1006 && result.error == "wrong Sec-WebSocket-Accept");
    result = get([](std::string) { return ""; });
    CHECK(result.status == 0 && result.error == "the handshake took too long");

    const auto fails = [&](HttpRequest request) {
        const Result failed = wait(runtime, runtime.request(std::move(request)));
        CHECK(failed.status == 0);
        return failed.error;
    };
    CHECK(!fails(to("http://127.0.0.1:1/")).empty());
    CHECK(!fails(to("ws://127.0.0.1:1/")).empty());
    HttpRequest request = to("ws://127.0.0.1:1/");
    request.public_only = true;
    CHECK(fails(request) == "the address is not public");
    request.headers = {{"sec-websocket-key", "a"}};
    CHECK(fails(request) == "the header sec-websocket-key can't be set");
    request.headers = {{"A", "a\r\nB: b"}};
    CHECK(fails(request) == "invalid value of the header A");
}

// Lua that does not poll must not fill the memory, and nothing gets lost.
void slow_reader() {
    const std::string block = frame(0x82, std::string(50000, 'a')) + frame(0x81, "") + frame(0x81, std::string(100, 'b'));
    std::string all;
    for (int i = 0; i < 1000; ++i) all += block;
    Server server([](Server &self, const Parsed &) { self.close(); }, all + frame(0x88, ws::write_close(1000, "")));
    Runtime runtime;
    const Id id = runtime.request(to(server.url()));
    std::this_thread::sleep_for(std::chrono::milliseconds(700));
    std::size_t size = 0, most = 0;
    bool first = true;
    const Result result = wait(runtime, id, [&](const Event &event) {
        size += event.data.size();
        if (first && event.type == Type::Message) {
            most = event.link->unread;
            first = false;
        }
        if (event.type == Type::Close) size -= event.data.size();
        if (event.type == Type::Response) size -= event.data.size();
    });
    CHECK(most < 2 * Runtime::kMaxUnread);
    CHECK(result.messages == 3000 && size == 1000 * 50100 && result.code == 1000);
}

// Both directions at once, more than all buffers hold.
void large() {
    std::size_t got = 0;
    {
        Server server([&](Server &self, const Parsed &frame_) {
            if (frame_.first == 0x88) return self.close();
            got += frame_.payload.size();
            self.send(frame(frame_.first, frame_.payload));
        }, "");
        Runtime runtime;
        const Id id = runtime.request(to(server.url()));
        std::string data(3000000, '\0');
        for (std::size_t i = 0; i < data.size(); ++i) data[i] = static_cast<char>(i * 7 + (i >> 8));
        int back = 0;
        wait(runtime, id, [&](const Event &event) {
            if (event.type == Type::Response) {
                for (int i = 0; i < 10; ++i) CHECK(runtime.send_message(id, data, true));
                CHECK(*runtime.unsent(id) > 0);
            }
            if (event.type != Type::Message) return;
            CHECK(event.data == data);
            if (++back == 10) {
                CHECK(*runtime.unsent(id) == 0);
                runtime.close_socket(id, 1000, "");
            }
        });
        CHECK(back == 10);
    }
    CHECK(got == 30000000);
}

void shutdown() {
    for (int round = 0; round < 40; ++round) {
        Server server([](Server &self, const Parsed &frame_) { self.send(frame(0x82, frame_.payload)); }, frame(0x81, "a"));
        Runtime runtime;
        const Id id = runtime.request(to(server.url()));
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(round / 4);
        while (std::chrono::steady_clock::now() < end) {
            if (const auto event = runtime.poll(); event && event->type == Type::Message) runtime.send_message(id, std::string(100000, 'x'), true);
        }
        if (round % 3 == 0) runtime.close_socket(id, 1000, "");
    }
}

int echo(int argc, char **argv) {
    HttpRequest request = to(argv[2]);
    request.connect_timeout_ms = 5000;
    request.max_size = 1 << 26;
    std::string close;
    for (int i = 3; i < argc; ++i) {
        const std::string option = argv[i], value = option.substr(option.find('=') + 1);
        if (option.rfind("ca=", 0) == 0) {
            std::stringstream text;
            text << std::ifstream(value, std::ios::binary).rdbuf();
            request.ca = text.str();
        } else if (option.rfind("connect=", 0) == 0) {
            request.connect.push_back(value);
        } else if (option.rfind("protocol=", 0) == 0) {
            request.headers.emplace_back("Sec-WebSocket-Protocol", value);
        } else if (option == "compression") {
            request.compression = true;
        }
    }
    Runtime runtime;
    const Id id = runtime.request(std::move(request));
    const Result result = wait(runtime, id, [&](const Event &event) {
        if (event.type != Type::Message) return;
        if (event.data == "close please") runtime.close_socket(id, 3000, "as you wish");
        else runtime.send_message(id, event.data, event.binary);
    }, 30000);
    std::printf("%d|%d|%s|%s\n", result.status, result.code, result.reason.c_str(), result.error.c_str());
    return 0;
}

}  // namespace

int main(int argc, char **argv) {
    if (argc >= 3 && std::strcmp(argv[1], "--echo") == 0) return echo(argc, argv);
    const std::pair<const char *, void (*)()> tests[] = {{"handshake", handshake}, {"frames", frames}, {"utf8", utf8}, {"compression", compression},
        {"random_input", random_input}, {"talk", talk}, {"closing", closing}, {"refused", refused}, {"slow_reader", slow_reader}, {"large", large}, {"shutdown", shutdown}};
    for (const auto &[name, test] : tests) {
        if (argc > 1 && std::strcmp(argv[1], name) != 0) continue;
        const int before = failures;
        const double seconds = seconds_of(test);
        std::printf("%s: %s (%.2f s)\n", name, failures == before ? "ok" : "FAILED", seconds);
        std::fflush(stdout);
    }
    return failures == 0 ? 0 : 1;
}

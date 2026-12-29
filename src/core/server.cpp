#include "server.hpp"

#include "net.hpp"
#include "text.hpp"

#include <llhttp.h>

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <tuple>

namespace lucid {
namespace {

constexpr std::uint64_t kLingerMs = 2000;
constexpr std::uint64_t kPingMs = 30000;       // to WebSockets, two without any sign of life are too many
constexpr std::uint64_t kCloseMs = 10000;      // for the answer to our Close frame
constexpr std::size_t kMaxHeaders = 128;
constexpr std::size_t kMinRate = 1024;         // bytes per second of a body, after the first `body_timeout_ms`
constexpr std::size_t kMaxPongs = 1024 * 1024;  // unsent bytes, more Pings are not answered

const char *reason_of(int status) {
    switch (status) {
    case 101: return "Switching Protocols";
    case 200: return "OK";
    case 201: return "Created";
    case 202: return "Accepted";
    case 204: return "No Content";
    case 206: return "Partial Content";
    case 301: return "Moved Permanently";
    case 302: return "Found";
    case 303: return "See Other";
    case 304: return "Not Modified";
    case 307: return "Temporary Redirect";
    case 308: return "Permanent Redirect";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 408: return "Request Timeout";
    case 409: return "Conflict";
    case 410: return "Gone";
    case 413: return "Content Too Large";
    case 416: return "Range Not Satisfiable";
    case 417: return "Expectation Failed";
    case 422: return "Unprocessable Content";
    case 426: return "Upgrade Required";
    case 429: return "Too Many Requests";
    case 431: return "Request Header Fields Too Large";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    case 502: return "Bad Gateway";
    case 503: return "Service Unavailable";
    case 504: return "Gateway Timeout";
    case 505: return "HTTP Version Not Supported";
    default: return "";
    }
}

// Not strftime, its names depend on the locale.
std::string date() {
    static const char *const kDays[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    static const char *const kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    const std::time_t now = std::time(nullptr);
    std::tm parts{};
#if defined(_WIN32)
    gmtime_s(&parts, &now);
#else
    gmtime_r(&now, &parts);
#endif
    char text[64];
    std::snprintf(text, sizeof(text), "%s, %02d %s %d %02d:%02d:%02d GMT", kDays[parts.tm_wday], parts.tm_mday, kMonths[parts.tm_mon],
                  parts.tm_year + 1900, parts.tm_hour, parts.tm_min, parts.tm_sec);
    return text;
}

bool is_token(const std::string &text) {
    static const char kAllowed[] = "!#$%&'*+-.^_`|~0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
    return !text.empty() && text.find_first_not_of(kAllowed) == std::string::npos;
}

bool has_word(std::string_view list, std::string_view word) {
    while (!list.empty()) {
        const std::size_t end = std::min(list.find(','), list.size());
        std::string_view part = list.substr(0, end);
        while (!part.empty() && (part.front() == ' ' || part.front() == '\t')) part.remove_prefix(1);
        while (!part.empty() && (part.back() == ' ' || part.back() == '\t')) part.remove_suffix(1);
        if (same_text(part, word)) return true;
        list.remove_prefix(std::min(end + 1, list.size()));
    }
    return false;
}

}  // namespace

std::string check_response(const Response &response) {
    if (response.status < 200 || response.status > 599) return "status must be from 200 to 599";
    for (const auto &[name, value] : response.headers) {
        if (!is_token(name)) return "invalid name of a header";
        for (const char c : value) {
            if (c == '\r' || c == '\n' || c == '\0') return "invalid value of the header " + name;
        }
        for (const char *own : {"Content-Length", "Transfer-Encoding", "Connection", "Upgrade", "Sec-WebSocket-Accept", "Sec-WebSocket-Extensions"}) {
            if (same_text(name, own)) return "the header " + name + " can't be set";
        }
    }
    return {};
}

struct HttpServer::Listener {
    uv_tcp_t tcp{};
    HttpServer *server = nullptr;
    Id id = 0;
    std::shared_ptr<const ServeOptions> options;
    std::size_t connections = 0;
};

struct HttpServer::Connection {
    enum class State : std::uint8_t {
        Reading,    // a request, or nothing between two of them
        Handling,   // Lua has it
        Answering,  // the answer is complete, a part of it is not sent yet
        Socket,     // a WebSocket
        Lingering,  // everything is said, waits for the client to close
        Closed
    };

    struct Write {
        uv_write_t request{};
        std::string data;
        std::shared_ptr<Link> link;
        std::size_t counted;  // in Link::unsent
    };

    uv_tcp_t tcp{};
    uv_timer_t timer{};
    uv_shutdown_t shutdown{};
    int handles = 2;
    HttpServer *server = nullptr;
    Listener *listener = nullptr;  // nothing once it is closed
    std::shared_ptr<const ServeOptions> options;
    State state = State::Reading;
    std::string address, local_address;
    int port = 0, local_port = 0;

    bool stopped = false;    // reading
    bool eof = false;
    std::uint64_t given = 0;      // bytes to write, ever
    std::uint64_t last_sent = 0;  // at the last look of the timer
    std::uint64_t served = 0;
    std::uint64_t idle_since = 0;

    // the request
    llhttp_t parser{};
    bool receiving = false, in_body = false;
    int failure = 0;  // status for what a callback of the parser refused
    std::string target, name, value, headers, body, pending;
    std::size_t head_size = 0, header_count = 0, hosts = 0;
    std::uint64_t body_start = 0;
    bool wants_continue = false;
    bool upgrade_header = false, connection_header = false, version_header = false;
    std::string key, offers;
    std::size_t held = 0;  // of HttpServer::buffered_

    // the answer
    Id id = 0;
    std::shared_ptr<Link> link;
    bool keep_alive = false, head_only = false, old = false, started = false, chunked = false, no_body = false;
    std::uint64_t left = 0;  // of a body with a known size

    // WebSocket
    ws::Encoder encoder{ws::Side::Server};
    std::unique_ptr<ws::Decoder> decoder;
    bool closing = false;  // our Close frame is sent
    std::optional<ws::CloseReason> goodbye;
    int silence = 0;

    static Connection *of(llhttp_t *parser) { return static_cast<Connection *>(parser->data); }

    std::uint64_t sent() const { return given - uv_stream_get_write_queue_size(reinterpret_cast<const uv_stream_t *>(&tcp)); }

    void hold(std::size_t size) {
        held += size;
        server->buffered_ += size;
    }
    void let_go() {
        server->buffered_ -= held;
        held = 0;
    }

    void start_timer(std::uint64_t ms) {
        uv_timer_start(&timer, [](uv_timer_t *handle) { static_cast<Connection *>(handle->data)->on_timer(); }, ms, 0);
    }

    void on_timer() {
        const std::uint64_t now_sent = sent();
        const bool waits = uv_stream_get_write_queue_size(reinterpret_cast<const uv_stream_t *>(&tcp)) != 0;
        const bool stuck = waits && now_sent == last_sent;
        last_sent = now_sent;
        switch (state) {
        case State::Reading:
            if (receiving) fail(408);
            else destroy({});
            return;
        case State::Handling:
        case State::Answering:
            if (stuck) destroy("the client does not take the answer");
            else if (waits) start_timer(options->write_timeout_ms);
            return;
        case State::Socket:
            if (closing) {
                lost("the client did not answer the close frame");
            } else if (stuck) {
                lost("the client does not take the messages");
            } else if (!stopped && ++silence > 2) {
                lost("the client is gone");
            } else {
                if (!waits) write(encoder.control(ws::Op::Ping, {}));
                if (state == State::Socket) start_timer(kPingMs);
            }
            return;
        case State::Lingering:
            if (waits && !stuck) start_timer(kLingerMs);
            else destroy({});
            return;
        case State::Closed: return;
        }
    }

    void start_reading() {
        if (eof || state == State::Closed) return;
        stopped = false;
        uv_read_start(reinterpret_cast<uv_stream_t *>(&tcp), [](uv_handle_t *handle, std::size_t, uv_buf_t *buffer) {
            auto &shared = static_cast<Connection *>(handle->data)->server->buffer_;
            *buffer = uv_buf_init(shared.data(), static_cast<unsigned int>(shared.size()));
        }, [](uv_stream_t *stream, ssize_t size, const uv_buf_t *buffer) {
            auto *self = static_cast<Connection *>(stream->data);
            if (size > 0) self->feed({buffer->base, static_cast<std::size_t>(size)});
            else if (size < 0) self->on_end(static_cast<int>(size));
        });
    }

    void stop_reading() {
        stopped = true;
        uv_read_stop(reinterpret_cast<uv_stream_t *>(&tcp));
    }

    void on_end(int status) {
        eof = true;
        stop_reading();
        if (state == State::Answering && status == UV_EOF) {
            keep_alive = false;  // the rest of the answer still goes out
            return;
        }
        const std::string error = status == UV_EOF ? "the client left" : describe(status);
        if (state == State::Socket) lost(goodbye ? std::string() : error);
        else destroy(error);
    }

    void feed(std::string_view data) {
        switch (state) {
        case State::Reading: parse(data); return;
        case State::Handling:
        case State::Answering:
            pending.append(data);
            if (pending.size() >= kMaxPending) stop_reading();
            return;
        case State::Socket: {
            silence = 0;
            const bool fine = decoder->feed(data);
            if (state != State::Socket) return;
            if (!fine) {
                const int code = decoder->code();
                const std::string error = decoder->error();
                if (!closing) write(encoder.control(ws::Op::Close, ws::write_close(code, error)));
                release(error, code);
                linger();
            } else if (goodbye) {
                if (!closing) write(encoder.control(ws::Op::Close, ws::write_close(goodbye->code, {})));
                release({}, goodbye->code, goodbye->text);
                linger();
            } else if (link->paused || link->held) {
                stop_reading();
            }
            return;
        }
        case State::Lingering:
        case State::Closed: return;
        }
    }

    // --- requests

    void parse(std::string_view data) {
        if (!receiving) {
            receiving = true;
            if (listener != nullptr) options = listener->options;  // they can change between two requests
            start_timer(options->header_timeout_ms);
        }
        const llhttp_errno_t code = llhttp_execute(&parser, data.data(), data.size());
        if (code == HPE_OK) {
            if (!in_body) return;
            // a client that sends a byte now and then would keep its place forever
            const std::uint64_t time = uv_now(server->loop_) - body_start;
            if (time > options->body_timeout_ms && body.size() < time / 1000 * kMinRate) fail(408);
            else start_timer(options->body_timeout_ms);
            return;
        }
        if (code != HPE_PAUSED) {
            fail(failure != 0 ? failure : code == HPE_INVALID_VERSION ? 505 : 400);
            return;
        }
        const auto used = static_cast<std::size_t>(llhttp_get_error_pos(&parser) - data.data());
        llhttp_resume(&parser);
        pending.assign(data.substr(used));
        dispatch();
    }

    int refuse(int status) {
        failure = status;
        return HPE_USER;
    }

    int count_head(std::size_t size) {
        head_size += size;
        return head_size > options->max_head ? refuse(431) : 0;
    }

    int on_header() {
        value.erase(value.find_last_not_of(" \t") + 1);
        // trailers after a body in chunks tell nothing that anybody asked for
        if (!in_body) {
            if (++header_count > kMaxHeaders) return refuse(431);
            if (same_text(name, "Host")) ++hosts;
            else if (same_text(name, "Expect")) wants_continue = same_text(value, "100-continue");
            else if (same_text(name, "Upgrade")) upgrade_header = has_word(value, "websocket");
            else if (same_text(name, "Connection")) connection_header = connection_header || has_word(value, "upgrade");
            else if (same_text(name, "Sec-WebSocket-Version")) version_header = value == "13";
            else if (same_text(name, "Sec-WebSocket-Key")) key = key.empty() ? value : "?";
            else if (same_text(name, "Sec-WebSocket-Extensions")) offers += (offers.empty() ? "" : ",") + value;
            headers.append(name).append(": ").append(value).append("\r\n");
        }
        name.clear();
        value.clear();
        return 0;
    }

    int on_headers() {
        old = parser.http_major == 1 && parser.http_minor == 0;
        if (parser.http_major != 1) return refuse(505);
        if (hosts > 1 || (hosts == 0 && !old)) return refuse(400);
        if (parser.method == HTTP_CONNECT) return refuse(501);
        // what follows is parsed as HTTP unless Lua accepts a WebSocket
        parser.upgrade = 0;
        const bool has_size = (parser.flags & F_CONTENT_LENGTH) != 0;
        if (has_size && parser.content_length > options->max_body) return refuse(413);
        if (has_size && server->buffered_ + parser.content_length > kMaxBuffered) return refuse(503);
        in_body = true;
        body_start = uv_now(server->loop_);
        if (wants_continue && !old && (!has_size || parser.content_length != 0)) write("HTTP/1.1 100 Continue\r\n\r\n");
        return state == State::Closed ? static_cast<int>(HPE_USER) : 0;
    }

    int on_body(const char *data, std::size_t size) {
        if (body.size() + size > options->max_body) return refuse(413);
        if (server->buffered_ + size > kMaxBuffered) return refuse(503);
        body.append(data, size);
        hold(size);
        return 0;
    }

    static const llhttp_settings_t *settings() {
        static const llhttp_settings_t kSettings = [] {
            llhttp_settings_t out;
            llhttp_settings_init(&out);
            out.on_url = [](llhttp_t *parser, const char *at, std::size_t size) {
                of(parser)->target.append(at, size);
                return of(parser)->count_head(size);
            };
            out.on_header_field = [](llhttp_t *parser, const char *at, std::size_t size) {
                of(parser)->name.append(at, size);
                return of(parser)->count_head(size + 4);
            };
            out.on_header_value = [](llhttp_t *parser, const char *at, std::size_t size) {
                of(parser)->value.append(at, size);
                return of(parser)->count_head(size);
            };
            out.on_header_value_complete = [](llhttp_t *parser) { return of(parser)->on_header(); };
            out.on_headers_complete = [](llhttp_t *parser) { return of(parser)->on_headers(); };
            out.on_body = [](llhttp_t *parser, const char *at, std::size_t size) { return of(parser)->on_body(at, size); };
            out.on_message_complete = [](llhttp_t *) { return static_cast<int>(HPE_PAUSED); };
            return out;
        }();
        return &kSettings;
    }

    bool is_socket() const {
        return upgrade_header && connection_header && version_header && key.size() == 24 && !old && parser.method == HTTP_GET && body.empty();
    }

    void dispatch() {
        uv_timer_stop(&timer);
        served += 1;
        keep_alive = llhttp_should_keep_alive(&parser) != 0 && served < options->keep_alive_count;
        head_only = parser.method == HTTP_HEAD;
        state = State::Handling;
        started = chunked = no_body = false;
        if (listener == nullptr) {
            fail(503);
            return;
        }

        auto incoming = std::make_shared<Incoming>();
        incoming->method = llhttp_method_name(static_cast<llhttp_method_t>(parser.method));
        // a proxy can send the whole url
        if (const std::size_t scheme = target.find("://"); scheme != std::string::npos && target[0] != '/') {
            const std::size_t path = target.find_first_of("/?", scheme + 3);
            target.erase(0, path);
            if (target.empty() || target[0] != '/') target.insert(target.begin(), '/');
        }
        incoming->target = std::move(target);
        incoming->headers = std::move(headers);
        incoming->body = std::move(body);
        incoming->address = address;
        incoming->port = port;
        incoming->local_address = local_address;
        incoming->local_port = local_port;
        incoming->socket = is_socket();

        id = server->next_id_();
        link = std::make_shared<Link>();
        server->requests_.emplace(id, this);
        Event event{Event::Type::Request};
        event.id = listener->id;
        event.peer = id;
        event.link = link;
        event.request = std::move(incoming);
        server->emit_(std::move(event));
        if (pending.size() >= kMaxPending) stop_reading();
    }

    // The answer is out, the next request may already be there.
    void next() {
        if (!keep_alive || eof || listener == nullptr) {
            linger();
            return;
        }
        state = State::Reading;
        receiving = in_body = wants_continue = upgrade_header = connection_header = version_header = false;
        head_size = header_count = hosts = 0;
        for (std::string *text : {&target, &name, &value, &headers, &body, &key, &offers}) text->clear();
        idle_since = uv_now(server->loop_);
        start_timer(options->keep_alive_timeout_ms);
        if (stopped) start_reading();
        const std::string rest = std::move(pending);
        pending.clear();
        if (!rest.empty()) parse(rest);
    }

    // An answer that Lua has no part in, nothing is read after it.
    void fail(int status) {
        const std::string text = reason_of(status);
        write("HTTP/1.1 " + std::to_string(status) + " " + text + "\r\nDate: " + date() + "\r\nContent-Type: text/plain\r\nContent-Length: " +
              std::to_string(text.size()) + "\r\nConnection: close\r\n\r\n" + text);
        linger();
    }

    std::string head_of(const Response &response) {
        std::string head = "HTTP/1.1 " + std::to_string(response.status) + " " + reason_of(response.status) + "\r\n";
        bool dated = false;
        for (const auto &[header, text] : response.headers) {
            dated = dated || same_text(header, "Date");
            head.append(header).append(": ").append(text).append("\r\n");
        }
        if (!dated) head += "Date: " + date() + "\r\n";
        return head;
    }

    void respond(Response response) {
        started = true;
        if (listener == nullptr) keep_alive = false;
        no_body = head_only || response.status == 204 || response.status == 304;
        const bool whole = response.body.has_value();
        const std::optional<std::uint64_t> size = whole ? response.body->size() : response.size;
        if (!size && old) keep_alive = false;  // the end of the connection is the end of the body
        chunked = !size && !old;
        left = size.value_or(UINT64_MAX);

        std::string head = head_of(response);
        if (response.status != 204 && response.status != 304) {
            if (size) head += "Content-Length: " + std::to_string(*size) + "\r\n";
            else if (chunked) head += "Transfer-Encoding: chunked\r\n";
        }
        if (!keep_alive) head += "Connection: close\r\n";
        else if (old) head += "Connection: keep-alive\r\n";
        head += "\r\n";
        // two writes for a large body: rather that than a copy
        if (whole && !no_body && response.body->size() < 16 * 1024) head += *response.body;
        const bool rest = whole && !no_body && response.body->size() >= 16 * 1024;
        write(std::move(head));
        if (rest && state == State::Handling) write(std::move(*response.body));
        if (whole && state == State::Handling) answered();
    }

    void send_body(std::string data) {
        const std::size_t size = data.size();
        if (no_body) {
            link->unsent -= size;
            return;
        }
        if (!chunked) {
            left -= std::min<std::uint64_t>(left, size);
            write(std::move(data), size);
            return;
        }
        char length[24];
        std::snprintf(length, sizeof(length), "%zx\r\n", size);
        data.insert(0, length);
        data.append("\r\n");
        write(std::move(data), size);
    }

    void end_body() {
        if (chunked && !no_body) write("0\r\n\r\n");
        // the client waits for bytes that never come, only the end of the connection tells it
        if (!chunked && !old && !no_body && left != 0) destroy("the answer is shorter than its size");
        else if (state == State::Handling) answered();
    }

    void answered() {
        state = State::Answering;
        check_flushed();
    }

    void check_flushed() {
        if (state != State::Answering || uv_stream_get_write_queue_size(reinterpret_cast<uv_stream_t *>(&tcp)) != 0) return;
        let_go();
        release({});
        next();
    }

    // --- WebSocket

    void accept(const Response &response, bool compression, std::uint64_t max_size) {
        std::string head = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " + ws::accept_of(key) + "\r\n";
        for (const auto &[header, text] : response.headers) head.append(header).append(": ").append(text).append("\r\n");

        ws::Decoder::Handler handler;
        handler.message = [this](std::string data, bool binary) {
            Event event{Event::Type::Message};
            event.id = id;
            event.data = std::move(data);
            event.binary = binary;
            event.link = link;
            const std::size_t size = event.weight();
            if (link->unread.fetch_add(size) + size >= Runtime::kMaxUnread) link->paused = true;
            server->emit_(std::move(event));
        };
        handler.control = [this](ws::Op op, std::string_view payload) {
            if (op == ws::Op::Close) goodbye = ws::read_close(payload);
            else if (op == ws::Op::Ping && !closing && given - sent() < kMaxPongs) write(encoder.control(ws::Op::Pong, payload));
        };
        decoder = std::make_unique<ws::Decoder>(std::move(handler), max_size, ws::Side::Server);

        ws::Compression agreed;
        if (compression) {
            const std::string extension = ws::choose_compression(offers, agreed);
            if (agreed.enabled && encoder.compress(agreed) && decoder->compress(agreed)) head += "Sec-WebSocket-Extensions: " + extension + "\r\n";
            else if (agreed.enabled) return destroy("out of memory");
        }

        let_go();
        state = State::Socket;
        write(head + "\r\n");
        if (state != State::Socket) return;
        start_timer(kPingMs);
        if (stopped) start_reading();
        const std::string rest = std::move(pending);
        pending.clear();
        if (!rest.empty()) feed(rest);
    }

    bool send(std::string_view data, bool binary) {
        if (closing) return false;
        std::string frame = encoder.message(data, binary);
        if (frame.empty()) {
            lost("out of memory");
            return false;
        }
        write(std::move(frame), data.size());
        return true;
    }

    void close(int code, const std::string &reason) {
        if (closing) return;
        closing = true;
        write(encoder.control(ws::Op::Close, ws::write_close(code, reason)));
        if (state == State::Socket) start_timer(kCloseMs);
    }

    // A WebSocket without a proper end.
    void lost(std::string error) {
        release(std::move(error), ws::kLost);
        destroy({});
    }

    // --- the end

    void write(std::string data, std::size_t counted = 0) {
        if (state == State::Closed) {
            if (counted != 0) link->unsent -= counted;
            return;
        }
        auto *one = new Write;
        one->request.data = one;
        one->data = std::move(data);
        one->link = link;
        one->counted = counted;
        given += one->data.size();
        const uv_buf_t buffer = uv_buf_init(one->data.data(), static_cast<unsigned int>(one->data.size()));
        const int status = uv_write(&one->request, reinterpret_cast<uv_stream_t *>(&tcp), &buffer, 1, [](uv_write_t *request, int code) {
            const std::unique_ptr<Write> done(static_cast<Write *>(request->data));
            if (done->counted != 0) done->link->unsent -= done->counted;
            auto *self = static_cast<Connection *>(request->handle->data);
            if (self->state == State::Closed) return;
            if (code != 0) self->broken(describe(code));
            else self->check_flushed();
        });
        if (status != 0) {
            if (counted != 0) one->link->unsent -= counted;
            delete one;
            broken(describe(status));
            return;
        }
        if ((state == State::Handling || state == State::Answering) && !uv_is_active(reinterpret_cast<uv_handle_t *>(&timer))) {
            last_sent = sent();
            start_timer(options->write_timeout_ms);
        }
    }

    void broken(std::string error) {
        if (state == State::Socket) lost(std::move(error));
        else destroy(std::move(error));
    }

    // Lua hears nothing more of the id.
    void release(std::string error, int code = 0, std::string reason = {}) {
        if (id == 0) return;
        Event event{Event::Type::Close};
        event.id = id;
        event.data = std::move(error);
        event.port = code;
        event.url = std::move(reason);
        server->requests_.erase(id);
        id = 0;
        server->emit_(std::move(event));
    }

    // Closing with unread input would reset the connection and the client could lose the answer.
    void linger() {
        if (state == State::Closed) return;
        release({});
        let_go();
        state = State::Lingering;
        shutdown.data = this;
        const int status = uv_shutdown(&shutdown, reinterpret_cast<uv_stream_t *>(&tcp), [](uv_shutdown_t *request, int code) {
            auto *self = static_cast<Connection *>(request->data);
            if (self->state != State::Closed && (code != 0 || self->eof)) self->destroy({});
        });
        if (status != 0) {
            destroy({});
            return;
        }
        last_sent = sent();
        start_timer(kLingerMs);
        if (stopped) start_reading();
    }

    void destroy(std::string error) {
        if (state == State::Closed) return;
        release(std::move(error));
        let_go();
        state = State::Closed;
        if (listener != nullptr) listener->connections -= 1;
        server->connections_.erase(this);
        const auto closed = [](uv_handle_t *handle) {
            auto *self = static_cast<Connection *>(handle->data);
            if (--self->handles == 0) delete self;
        };
        uv_close(reinterpret_cast<uv_handle_t *>(&timer), closed);
        uv_close(reinterpret_cast<uv_handle_t *>(&tcp), closed);
    }
};

HttpServer::HttpServer(uv_loop_t *loop, Emit emit, NextId next_id) : loop_(loop), emit_(std::move(emit)), next_id_(std::move(next_id)), buffer_(64 * 1024) {}

HttpServer::~HttpServer() {
    while (!listeners_.empty()) cancel(listeners_.begin()->first);
    while (!connections_.empty()) (*connections_.begin())->destroy({});
}

int HttpServer::listen(Id id, const ServeOptions &options, int &port) {
    sockaddr_storage address{};
    if (const int status = to_address(options.host, options.port, address); status != 0) return status;
    auto *listener = new Listener;
    listener->server = this;
    listener->id = id;
    listener->options = std::make_shared<ServeOptions>(options);
    listener->tcp.data = listener;
    uv_tcp_init(loop_, &listener->tcp);

    int status = uv_tcp_bind(&listener->tcp, reinterpret_cast<const sockaddr *>(&address), 0);
    if (status == 0) {
        status = uv_listen(reinterpret_cast<uv_stream_t *>(&listener->tcp), 512, [](uv_stream_t *stream, int code) {
            auto *from = static_cast<Listener *>(stream->data);
            if (code == 0) from->server->on_connection(from);
        });
    }
    if (status != 0) {
        uv_close(reinterpret_cast<uv_handle_t *>(&listener->tcp), [](uv_handle_t *handle) { delete static_cast<Listener *>(handle->data); });
        return status;
    }
    port = local_of(&listener->tcp).second;
    listeners_.emplace(id, listener);
    return 0;
}

void HttpServer::on_connection(Listener *listener) {
    auto *connection = new Connection;
    connection->server = this;
    connection->listener = listener;
    connection->options = listener->options;
    connection->tcp.data = connection;
    connection->timer.data = connection;
    uv_tcp_init(loop_, &connection->tcp);
    uv_timer_init(loop_, &connection->timer);
    connections_.insert(connection);
    listener->connections += 1;
    if (uv_accept(reinterpret_cast<uv_stream_t *>(&listener->tcp), reinterpret_cast<uv_stream_t *>(&connection->tcp)) != 0) {
        connection->destroy({});
        return;
    }
    if (listener->connections > listener->options->limit) {
        // one that only waits for the next request makes room
        Connection *oldest = nullptr;
        for (Connection *other : connections_) {
            if (other == connection || other->listener != listener || other->state != Connection::State::Reading || other->receiving) continue;
            if (oldest == nullptr || other->idle_since < oldest->idle_since) oldest = other;
        }
        (oldest != nullptr ? oldest : connection)->destroy({});
        if (oldest == nullptr) return;
    }
    uv_tcp_nodelay(&connection->tcp, 1);
    std::tie(connection->address, connection->port) = peer_of(&connection->tcp);
    std::tie(connection->local_address, connection->local_port) = local_of(&connection->tcp);
    llhttp_init(&connection->parser, HTTP_REQUEST, Connection::settings());
    connection->parser.data = connection;
    connection->idle_since = uv_now(loop_);
    connection->start_timer(listener->options->header_timeout_ms);
    connection->start_reading();
}

void HttpServer::configure(Id id, const ServeOptions &options) {
    const auto found = listeners_.find(id);
    if (found != listeners_.end()) found->second->options = std::make_shared<ServeOptions>(options);
}

HttpServer::Connection *HttpServer::find(Id id) {
    const auto found = requests_.find(id);
    return found == requests_.end() ? nullptr : found->second;
}

bool HttpServer::respond(Id id, Response response) {
    Connection *connection = find(id);
    if (connection == nullptr) return false;
    if (connection->state == Connection::State::Handling && !connection->started) connection->respond(std::move(response));
    return true;
}

bool HttpServer::send_body(Id id, std::string &data) {
    Connection *connection = find(id);
    if (connection == nullptr || connection->state != Connection::State::Handling || !connection->started) return false;
    connection->send_body(std::move(data));
    return true;
}

bool HttpServer::end_body(Id id) {
    Connection *connection = find(id);
    if (connection == nullptr) return false;
    if (connection->state == Connection::State::Handling && connection->started) connection->end_body();
    return true;
}

bool HttpServer::accept(Id id, Response response, bool compression, std::uint64_t max_size) {
    Connection *connection = find(id);
    if (connection == nullptr) return false;
    if (connection->state == Connection::State::Handling && !connection->started) connection->accept(response, compression, max_size);
    return true;
}

bool HttpServer::send(Id id, std::string &data, bool binary) {
    Connection *connection = find(id);
    return connection != nullptr && connection->state == Connection::State::Socket && connection->send(data, binary);
}

bool HttpServer::close(Id id, int code, const std::string &reason) {
    Connection *connection = find(id);
    if (connection == nullptr) return false;
    if (connection->state == Connection::State::Socket) connection->close(code, reason);
    return true;
}

bool HttpServer::resume(Id id) {
    Connection *connection = find(id);
    if (connection == nullptr) return false;
    if (connection->state == Connection::State::Socket && connection->stopped && !connection->link->paused && !connection->link->held) connection->start_reading();
    return true;
}

bool HttpServer::cancel(Id id) {
    if (Connection *connection = find(id)) {
        connection->destroy({});
        return true;
    }
    const auto found = listeners_.find(id);
    if (found == listeners_.end()) return false;
    Listener *listener = found->second;
    listeners_.erase(found);
    std::vector<Connection *> idle;
    for (Connection *connection : connections_) {
        if (connection->listener != listener) continue;
        connection->listener = nullptr;
        if (connection->state == Connection::State::Reading) idle.push_back(connection);
    }
    for (Connection *connection : idle) connection->destroy({});
    uv_close(reinterpret_cast<uv_handle_t *>(&listener->tcp), [](uv_handle_t *handle) { delete static_cast<Listener *>(handle->data); });
    Event event{Event::Type::Close};
    event.id = id;
    emit_(std::move(event));
    return true;
}

}  // namespace lucid

#include "http.hpp"

#include "websocket.hpp"

#include <curl/curl.h>

#include <cstring>
#include <unordered_set>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#endif

namespace lucid {
namespace {

// curl keeps process wide state, two runtimes can come and go at the same time
std::mutex global_mutex;
int global_users = 0;

// Linux distributions disagree about the place, macOS has the third
std::string system_certificates() {
#if !defined(_WIN32)
    for (const char *path : {"/etc/ssl/certs/ca-certificates.crt", "/etc/pki/tls/certs/ca-bundle.crt", "/etc/ssl/cert.pem",
                             "/etc/ssl/ca-bundle.pem", "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem"}) {
        struct stat info {};
        if (stat(path, &info) == 0 && S_ISREG(info.st_mode)) return path;
    }
#endif
    return {};
}

bool is_public4(std::uint32_t ip) {
    struct Range {
        std::uint32_t start;
        int bits;
    };
    // the special purpose registry of IANA
    static constexpr Range kReserved[] = {
        {0x00000000, 8},  {0x0A000000, 8},  {0x64400000, 10}, {0x7F000000, 8},  {0xA9FE0000, 16}, {0xAC100000, 12},
        {0xC0000000, 24}, {0xC0000200, 24}, {0xC0586300, 24}, {0xC0A80000, 16}, {0xC6120000, 15}, {0xC6336400, 24},
        {0xCB007100, 24}, {0xE0000000, 4},  {0xF0000000, 4},
    };
    for (const Range &range : kReserved) {
        if ((ip ^ range.start) >> (32 - range.bits) == 0) return false;
    }
    return true;
}

std::uint32_t read32(const std::uint8_t *bytes) {
    return std::uint32_t{bytes[0]} << 24 | std::uint32_t{bytes[1]} << 16 | std::uint32_t{bytes[2]} << 8 | bytes[3];
}

bool is_public6(const std::uint8_t *ip) {
    static constexpr std::uint8_t kNat64[12] = {0x00, 0x64, 0xFF, 0x9B};
    if (std::memcmp(ip, kNat64, 12) == 0) return is_public4(read32(ip + 12));
    // only 2000::/3 is given out. This also refuses ::1, ::ffff:a.b.c.d, fc00::/7, fe80::/10 and ff00::/8
    if ((ip[0] & 0xE0) != 0x20) return false;
    const std::uint32_t head = read32(ip);
    if (head >> 16 == 0x2002) return is_public4(read32(ip + 2));  // 6to4
    if (head >> 9 == 0x20010000 >> 9) return false;               // 2001::/23, Teredo and other protocols
    if (head == 0x20010DB8) return false;                         // documentation
    if (head >> 12 == 0x3FFF0000 >> 12) return false;
    return true;
}

bool has_control(const std::string &text) {
    for (const char c : text) {
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F) return true;
    }
    return false;
}

bool is_token(const std::string &text) {
    static const char kAllowed[] = "!#$%&'*+-.^_`|~0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
    return !text.empty() && text.find_first_not_of(kAllowed) == std::string::npos;
}

bool same_name(const std::string &a, const char *b) { return curl_strequal(a.c_str(), b) != 0; }

// Headers go out as they are, a line break would smuggle in more of them.
std::string check(const HttpRequest &request) {
    if (request.url.empty() || has_control(request.url)) return "invalid url";
    if (!is_token(request.method)) return "invalid method";
    for (const auto &[name, value] : request.headers) {
        if (!is_token(name)) return "invalid name of a header";
        for (const char c : value) {
            if (c == '\r' || c == '\n' || c == '\0') return "invalid value of the header " + name;
        }
    }
    if (request.websocket) {
        for (const auto &header : request.headers) {
            for (const char *own : {"Upgrade", "Connection", "Sec-WebSocket-Key", "Sec-WebSocket-Version", "Sec-WebSocket-Extensions",
                                    "Sec-WebSocket-Accept", "Content-Length", "Transfer-Encoding"}) {
                if (same_name(header.first, own)) return "the header " + header.first + " can't be set";
            }
        }
    }
    if (request.stream && (request.body || request.websocket || request.method == "GET" || request.method == "HEAD")) {
        return "this request can't have a body that comes later";
    }
    if (request.stream) {
        for (const auto &header : request.headers) {
            if (same_name(header.first, "Content-Length") || same_name(header.first, "Transfer-Encoding")) return "the header " + header.first + " can't be set";
        }
    }
    if (request.restricted && !request.dns.empty()) return "clients can't choose DNS servers";
    if (request.restricted && !request.proxy.empty()) return "clients can't use a proxy";
    if (request.restricted && !request.connect.empty()) return "clients can't choose the address to connect to";
    if (request.public_only && !request.proxy.empty()) return "a proxy can't be limited to public addresses";
    return {};
}

struct List {
    curl_slist *head = nullptr;
    ~List() { curl_slist_free_all(head); }
    void add(const std::string &line) {
        if (curl_slist *next = curl_slist_append(head, line.c_str())) head = next;
    }
};

}  // namespace

bool is_public(const sockaddr *address) {
    if (address->sa_family == AF_INET) {
        std::uint8_t ip[4];
        std::memcpy(ip, &reinterpret_cast<const sockaddr_in *>(address)->sin_addr, sizeof(ip));
        return is_public4(read32(ip));
    }
    if (address->sa_family == AF_INET6) {
        std::uint8_t ip[16];
        std::memcpy(ip, &reinterpret_cast<const sockaddr_in6 *>(address)->sin6_addr, sizeof(ip));
        return is_public6(ip);
    }
    return false;
}

bool is_local_port(int port) { return port == 27005 || (port >= 27015 && port <= 27030) || (port >= 27080 && port <= 27099); }

// Private, link local and carrier ( also Tailscale ) addresses.
static bool is_home4(std::uint32_t ip) {
    return ip >> 24 == 10 || ip >> 20 == 0xAC1 || ip >> 16 == 0xC0A8 || ip >> 16 == 0xA9FE || ip >> 22 == 0x64400000 >> 22;
}

bool is_allowed(const sockaddr *address, const std::vector<Interface> &own) {
    if (address->sa_family == AF_INET) {
        const auto *in4 = reinterpret_cast<const sockaddr_in *>(address);
        const std::uint32_t ip = ntohl(in4->sin_addr.s_addr);
        bool here = ip >> 24 == 127 || is_home4(ip);
        for (const Interface &one : own) {
            here = here || (is_public4(ip) && one.address.ss_family == AF_INET &&
                            reinterpret_cast<const sockaddr_in *>(&one.address)->sin_addr.s_addr == in4->sin_addr.s_addr);
        }
        return here ? is_local_port(ntohs(in4->sin_port)) : is_public4(ip);
    }
    if (address->sa_family != AF_INET6) return false;
    static constexpr std::uint8_t kLoopback[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    const auto *in6 = reinterpret_cast<const sockaddr_in6 *>(address);
    std::uint8_t ip[16];
    std::memcpy(ip, &in6->sin6_addr, sizeof(ip));
    const bool local_port = is_local_port(ntohs(in6->sin6_port));
    const bool home = (ip[0] & 0xFE) == 0xFC || (ip[0] == 0xFE && (ip[1] & 0xC0) == 0x80);  // fc00::/7, fe80::/10
    if (home || std::memcmp(ip, kLoopback, sizeof(ip)) == 0) return local_port;
    if (!is_public6(ip)) return false;
    for (const Interface &one : own) {
        if (one.address.ss_family != AF_INET6) continue;
        std::uint8_t mine[16], mask[16];
        std::memcpy(mine, &reinterpret_cast<const sockaddr_in6 *>(&one.address)->sin6_addr, sizeof(mine));
        std::memcpy(mask, &reinterpret_cast<const sockaddr_in6 *>(&one.mask)->sin6_addr, sizeof(mask));
        if (std::memcmp(ip, mine, sizeof(ip)) == 0) return local_port;
        // a tunnel can have a mask that covers the internet, a home network has at least 48 bits
        bool same = mask[0] == 0xFF && mask[5] == 0xFF;
        for (int i = 0; i < 16; ++i) same = same && ((ip[i] ^ mine[i]) & mask[i]) == 0;
        if (same) return local_port;
    }
    return true;
}

// Connections and DNS answers are shared inside of a pool. Requests with own DNS servers or limited to public addresses
// have own pools, so they never get a connection or an answer that was made under other rules.
struct Http::Pool {
    struct Watch {
        uv_poll_t poll{};
        Pool *pool = nullptr;
        curl_socket_t socket = CURL_SOCKET_BAD;
    };

    Http *http = nullptr;
    std::string key;
    CURLM *multi = nullptr;
    uv_timer_t *timer = nullptr;
    std::unordered_set<Watch *> watches;
    std::size_t active = 0;
    std::vector<Id> wake;  // WebSockets and uploads with something new to send

    ~Pool() {
        // no socket may be closed while it is still watched
        for (Watch *watch : watches) stop(watch);
        watches.clear();
        curl_multi_setopt(multi, CURLMOPT_SOCKETFUNCTION, nullptr);
        curl_multi_setopt(multi, CURLMOPT_TIMERFUNCTION, nullptr);
        curl_multi_cleanup(multi);
        timer->data = nullptr;
        uv_close(reinterpret_cast<uv_handle_t *>(timer), [](uv_handle_t *handle) { delete reinterpret_cast<uv_timer_t *>(handle); });
    }

    static void stop(Watch *watch) {
        uv_poll_stop(&watch->poll);
        uv_close(reinterpret_cast<uv_handle_t *>(&watch->poll), [](uv_handle_t *handle) { delete static_cast<Watch *>(handle->data); });
    }

    void act(curl_socket_t socket, int events) {
        int running = 0;
        curl_multi_socket_action(multi, socket, events, &running);
        wake_all();
        http->collect(this);  // may delete this pool
    }

    // Not from inside of a callback of curl, these only add to `wake`.
    void wake_all();

    static int on_socket(CURL *, curl_socket_t socket, int what, void *self, void *known) {
        auto *pool = static_cast<Pool *>(self);
        auto *watch = static_cast<Watch *>(known);
        if (what == CURL_POLL_REMOVE) {
            if (watch != nullptr) {
                curl_multi_assign(pool->multi, socket, nullptr);
                pool->watches.erase(watch);
                stop(watch);
            }
            return 0;
        }
        if (watch == nullptr) {
            watch = new Watch;
            watch->pool = pool;
            watch->socket = socket;
            if (uv_poll_init_socket(pool->http->loop_, &watch->poll, socket) != 0) {
                delete watch;
                return -1;
            }
            watch->poll.data = watch;
            pool->watches.insert(watch);
            curl_multi_assign(pool->multi, socket, watch);
        }
        const int events = (what & CURL_POLL_IN ? UV_READABLE : 0) | (what & CURL_POLL_OUT ? UV_WRITABLE : 0);
        uv_poll_start(&watch->poll, events, [](uv_poll_t *poll, int status, int ready) {
            const auto *owner = static_cast<Watch *>(poll->data);
            const int flags = status < 0 ? CURL_CSELECT_ERR
                                         : (ready & UV_READABLE ? CURL_CSELECT_IN : 0) | (ready & UV_WRITABLE ? CURL_CSELECT_OUT : 0);
            owner->pool->act(owner->socket, flags);
        });
        return 0;
    }

    static int on_timer(CURLM *, long ms, void *self) {
        auto *pool = static_cast<Pool *>(self);
        if (ms < 0) {
            uv_timer_stop(pool->timer);
        } else {
            // never directly from here, curl may not be called back into
            uv_timer_start(pool->timer, [](uv_timer_t *timer) {
                if (timer->data != nullptr) static_cast<Pool *>(timer->data)->act(CURL_SOCKET_TIMEOUT, 0);
            }, static_cast<std::uint64_t>(ms), 0);
        }
        return 0;
    }
};

// The part of a Transfer that only a WebSocket has. curl makes the connection and moves bytes, the protocol is ours.
struct Http::WebSocket {
    static constexpr std::uint64_t kCloseMs = 10000;  // for the answer of the peer to a Close frame
    static constexpr std::uint64_t kEndMs = 2000;     // for the peer to end the connection after both frames

    struct Frame {
        std::string bytes;
        std::size_t size;  // counted in Link::unsent
    };

    std::string key, protocols;
    ws::Encoder encoder;
    std::unique_ptr<ws::Decoder> decoder;
    std::deque<Frame> queue;
    std::size_t sent = 0;     // of the first frame
    bool open = false;
    bool closing = false;     // our Close frame is queued, the last one
    bool done = false;        // nothing of the peer matters any more, `code`, `reason` and `error` are final
    bool aborted = false;
    int code = ws::kLost;
    std::string reason, error;
    uv_timer_t *timer = nullptr;

    WebSocket() = default;
    WebSocket(const WebSocket &) = delete;
    WebSocket &operator=(const WebSocket &) = delete;
    ~WebSocket() {
        if (timer == nullptr) return;
        timer->data = nullptr;
        uv_close(reinterpret_cast<uv_handle_t *>(timer), [](uv_handle_t *handle) { delete reinterpret_cast<uv_timer_t *>(handle); });
    }
};

// The body of a request that comes piece by piece.
struct Http::Upload {
    std::deque<std::string> queue;
    std::size_t sent = 0;  // of the first piece
    bool ended = false;
};

struct Http::Transfer {
    Http *http = nullptr;
    Pool *pool = nullptr;
    Id id = 0;
    HttpRequest request;
    std::shared_ptr<Link> link;
    CURL *easy = nullptr;
    char error[CURL_ERROR_SIZE] = {};
    std::string headers;     // of the current response
    bool responded = false;
    bool blocked = false;    // an address was refused
    bool too_large = false;
    std::uint64_t received = 0;
    bool resting = false;    // curl was told to wait with the body
    bool waiting = false;    // curl has to be told about new data to send
    std::unique_ptr<WebSocket> ws;
    std::unique_ptr<Upload> upload;

    ~Transfer() {
        if (easy == nullptr) return;
        if (pool != nullptr) curl_multi_remove_handle(pool->multi, easy);
        curl_easy_cleanup(easy);
    }

    static std::size_t on_header(char *data, std::size_t, std::size_t size, void *self) {
        auto *transfer = static_cast<Transfer *>(self);
        if (transfer->responded) return size;  // trailers
        const std::string_view line(data, size);
        if (line.substr(0, 5) == "HTTP/") transfer->headers.clear();
        if (line != "\r\n" && line != "\n") {
            transfer->headers.append(line);
            return size;
        }
        // The first body byte of a stream can take long. 1xx and what may be a redirect are not the answer yet.
        long status = 0;
        curl_easy_getinfo(transfer->easy, CURLINFO_RESPONSE_CODE, &status);
        if (transfer->ws != nullptr) return status != 101 || transfer->open_socket() ? size : 0;
        if (status >= 200 && (status < 300 || status >= 400 || transfer->request.redirects == 0)) transfer->http->emit_response(transfer);
        return size;
    }

    static std::size_t on_body(char *data, std::size_t, std::size_t size, void *self) {
        auto *transfer = static_cast<Transfer *>(self);
        if (transfer->ws != nullptr && transfer->ws->done) return size;
        if (transfer->link->paused || transfer->link->held) {
            transfer->resting = true;
            return CURL_WRITEFUNC_PAUSE;  // the same bytes come again
        }
        if (transfer->ws != nullptr) {
            // bytes in front of the 101 are the body of a refusal
            if (transfer->ws->open && !transfer->ws->decoder->feed({data, size})) {
                transfer->fail_socket(transfer->ws->decoder->code(), transfer->ws->decoder->error());
            }
            return size;
        }
        if (!transfer->responded) transfer->http->emit_response(transfer);

        transfer->received += size;
        if (transfer->request.max_size != 0 && transfer->received > transfer->request.max_size) {
            transfer->too_large = true;
            return CURL_WRITEFUNC_ERROR;
        }
        if (size == 0) return 0;

        Event event{Event::Type::Data};
        event.id = transfer->id;
        event.data.assign(data, size);
        event.link = transfer->link;
        if (transfer->link->unread.fetch_add(size) + size >= Runtime::kMaxUnread) transfer->link->paused = true;
        transfer->http->emit_(std::move(event));
        return size;
    }

    static std::size_t on_upload(char *to, std::size_t, std::size_t room, void *self) {
        auto *transfer = static_cast<Transfer *>(self);
        Upload &upload = *transfer->upload;
        std::size_t used = 0;
        while (used < room && !upload.queue.empty()) {
            const std::string &piece = upload.queue.front();
            const std::size_t size = std::min(room - used, piece.size() - upload.sent);
            std::memcpy(to + used, piece.data() + upload.sent, size);
            used += size;
            upload.sent += size;
            transfer->link->unsent -= size;
            if (upload.sent != piece.size()) break;
            upload.queue.pop_front();
            upload.sent = 0;
        }
        if (used != 0 || upload.ended) return used;  // 0: that was all
        transfer->waiting = true;
        return CURL_READFUNC_PAUSE;
    }

    static std::size_t on_send(char *to, std::size_t, std::size_t room, void *self) {
        auto *transfer = static_cast<Transfer *>(self);
        WebSocket &ws = *transfer->ws;
        std::size_t used = 0;
        while (used < room && !ws.queue.empty()) {
            const WebSocket::Frame &frame = ws.queue.front();
            const std::size_t size = std::min(room - used, frame.bytes.size() - ws.sent);
            std::memcpy(to + used, frame.bytes.data() + ws.sent, size);
            used += size;
            ws.sent += size;
            if (ws.sent != frame.bytes.size()) break;
            transfer->link->unsent -= frame.size;
            ws.queue.pop_front();
            ws.sent = 0;
        }
        if (used != 0 || (ws.done && ws.closing)) return used;  // 0: that was all
        transfer->waiting = true;
        return CURL_READFUNC_PAUSE;
    }

    void deadline(std::uint64_t ms) {
        uv_timer_start(ws->timer, [](uv_timer_t *timer) {
            auto *late = static_cast<Transfer *>(timer->data);
            if (late != nullptr) late->http->finish(late, late->ws->open ? "the server did not answer the close frame" : "the handshake took too long");
        }, ms, 0);
    }

    // The server sent 101.
    bool open_socket() {
        ws::Compression compression;
        ws->error = ws::check_answer(headers, ws->key, ws->protocols, request.compression, compression);
        ws::Decoder::Handler handler;
        handler.message = [this](std::string data, bool binary) {
            Event event{Event::Type::Message};
            event.id = id;
            event.data = std::move(data);
            event.binary = binary;
            event.link = link;
            const std::size_t size = event.weight();
            if (link->unread.fetch_add(size) + size >= Runtime::kMaxUnread) link->paused = true;
            http->emit_(std::move(event));
        };
        handler.control = [this](ws::Op op, std::string_view payload) { on_control(op, payload); };
        ws->decoder = std::make_unique<ws::Decoder>(std::move(handler), request.max_size);
        if (ws->error.empty() && compression.enabled && !(ws->encoder.compress(compression) && ws->decoder->compress(compression))) ws->error = "out of memory";
        if (!ws->error.empty()) {
            ws->done = true;
            return false;
        }
        ws->open = true;
        uv_timer_stop(ws->timer);
        http->emit_response(this);
        return true;
    }

    void queue_frame(std::string bytes, std::size_t size) {
        ws->queue.push_back({std::move(bytes), size});
        if (pool != nullptr) pool->wake.push_back(id);
    }

    void queue_close(int code, std::string_view reason) {
        if (ws->closing) return;
        ws->closing = true;
        queue_frame(ws->encoder.control(ws::Op::Close, ws::write_close(code, reason)), 0);
    }

    void on_control(ws::Op op, std::string_view payload) {
        if (op == ws::Op::Ping && !ws->closing) queue_frame(ws->encoder.control(ws::Op::Pong, payload), 0);
        if (op != ws::Op::Close) return;
        ws::CloseReason answer = ws::read_close(payload);
        queue_close(answer.code, {});
        end_socket(answer.code, std::move(answer.text), {});
    }

    void fail_socket(int code, std::string error) {
        queue_close(code, error);
        end_socket(code, {}, std::move(error));
    }

    // Both sides are done: what is queued still goes out, then the server ends the connection.
    void end_socket(int code, std::string reason, std::string error) {
        ws->done = true;
        ws->code = code;
        ws->reason = std::move(reason);
        ws->error = std::move(error);
        if (pool != nullptr) pool->wake.push_back(id);
        deadline(WebSocket::kEndMs);
    }

    // The last moment before a connection: names are resolved, redirects followed.
    static curl_socket_t on_open(void *self, curlsocktype, curl_sockaddr *address) {
        auto *transfer = static_cast<Transfer *>(self);
        if (transfer->request.public_only && !is_public(&address->addr)) {
            transfer->blocked = true;
            return CURL_SOCKET_BAD;
        }
        if (transfer->request.restricted && !is_allowed(&address->addr, transfer->http->interfaces())) {
            transfer->blocked = true;
            return CURL_SOCKET_BAD;
        }
#if defined(SOCK_CLOEXEC)
        return socket(address->family, address->socktype | SOCK_CLOEXEC, address->protocol);
#else
        const curl_socket_t opened = socket(address->family, address->socktype, address->protocol);
#if !defined(_WIN32)
        if (opened != CURL_SOCKET_BAD) fcntl(opened, F_SETFD, FD_CLOEXEC);
#endif
        return opened;
#endif
    }
};

void Http::Pool::wake_all() {
    for (std::size_t i = 0; i < wake.size(); ++i) {
        const auto found = http->transfers_.find(wake[i]);
        if (found == http->transfers_.end()) continue;
        Transfer &transfer = *found->second;
        if (!transfer.waiting) continue;
        transfer.waiting = false;
        curl_easy_pause(transfer.easy, transfer.resting ? CURLPAUSE_RECV : CURLPAUSE_CONT);
    }
    wake.clear();
}

Http::Http(uv_loop_t *loop, Emit emit) : loop_(loop), emit_(std::move(emit)) {
    std::lock_guard<std::mutex> lock(global_mutex);
    if (global_users++ == 0) {
        if (const CURLcode code = curl_global_init(CURL_GLOBAL_DEFAULT); code != CURLE_OK) {
            error_ = std::string("curl: ") + curl_easy_strerror(code);
        }
    }
}

Http::~Http() {
    transfers_.clear();
    pools_.clear();
    std::lock_guard<std::mutex> lock(global_mutex);
    if (--global_users == 0) curl_global_cleanup();
}

// Asked again after a while: networks come and go.
const std::vector<Interface> &Http::interfaces() {
    const std::uint64_t now = uv_now(loop_);
    if (now < interfaces_until_) return interfaces_;
    uv_interface_address_t *list = nullptr;
    int count = 0;
    if (uv_interface_addresses(&list, &count) != 0) return interfaces_;
    interfaces_.clear();
    for (int i = 0; i < count; ++i) {
        Interface one{};
        const bool is6 = list[i].address.address4.sin_family == AF_INET6;
        std::memcpy(&one.address, &list[i].address, is6 ? sizeof(sockaddr_in6) : sizeof(sockaddr_in));
        std::memcpy(&one.mask, &list[i].netmask, is6 ? sizeof(sockaddr_in6) : sizeof(sockaddr_in));
        interfaces_.push_back(one);
    }
    uv_free_interface_addresses(list, count);
    interfaces_until_ = now + 5000;
    return interfaces_;
}

Http::Pool *Http::pool_for(const HttpRequest &request) {
    // sockets stay for long, they may not use up the connections of requests
    const std::string key = std::string(request.websocket ? "ws " : "") + (request.public_only ? "public " : "") + (request.http1 ? "http1 " : "") + request.dns;
    std::unique_ptr<Pool> &slot = pools_[key];
    if (slot == nullptr) {
        CURLM *multi = curl_multi_init();
        if (multi == nullptr) {
            pools_.erase(key);
            return nullptr;
        }
        slot = std::make_unique<Pool>();
        slot->http = this;
        slot->key = key;
        slot->multi = multi;
        slot->timer = new uv_timer_t;
        uv_timer_init(loop_, slot->timer);
        slot->timer->data = slot.get();
        curl_multi_setopt(multi, CURLMOPT_SOCKETFUNCTION, Pool::on_socket);
        curl_multi_setopt(multi, CURLMOPT_SOCKETDATA, slot.get());
        curl_multi_setopt(multi, CURLMOPT_TIMERFUNCTION, Pool::on_timer);
        curl_multi_setopt(multi, CURLMOPT_TIMERDATA, slot.get());
        curl_multi_setopt(multi, CURLMOPT_MAX_HOST_CONNECTIONS, request.websocket ? 0L : 16L);
        curl_multi_setopt(multi, CURLMOPT_MAX_TOTAL_CONNECTIONS, request.websocket ? 1024L : 256L);
    }
    return slot.get();
}

void Http::start(Id id, HttpRequest request, std::shared_ptr<Link> link) {
    auto owned = std::make_unique<Transfer>();
    Transfer *transfer = owned.get();
    transfer->http = this;
    transfer->id = id;
    transfer->request = std::move(request);
    transfer->link = std::move(link);
    transfers_.emplace(id, std::move(owned));

    const HttpRequest &wanted = transfer->request;
    if (wanted.websocket) {
        transfer->ws = std::make_unique<WebSocket>();
        transfer->ws->timer = new uv_timer_t;
        uv_timer_init(loop_, transfer->ws->timer);
        transfer->ws->timer->data = transfer;
        transfer->ws->key = ws::make_key();
        for (const auto &[name, value] : wanted.headers) {
            if (same_name(name, "Sec-WebSocket-Protocol")) transfer->ws->protocols += value + ",";
        }
    }
    if (std::string error = error_.empty() ? check(wanted) : error_; !error.empty()) {
        finish(transfer, std::move(error));
        return;
    }

    if (wanted.restricted && transfers_.size() > kMaxRestricted) {
        finish(transfer, "too many requests at once");
        return;
    }

    CURL *easy = transfer->easy = curl_easy_init();
    Pool *pool = easy == nullptr ? nullptr : pool_for(wanted);
    if (pool == nullptr) {
        finish(transfer, "out of memory");
        return;
    }

    CURLcode code = CURLE_OK;
    const auto set = [&](CURLoption option, auto value) {
        if (code == CURLE_OK) code = curl_easy_setopt(easy, option, value);
    };

    set(CURLOPT_PRIVATE, static_cast<void *>(transfer));
    set(CURLOPT_ERRORBUFFER, transfer->error);
    set(CURLOPT_NOSIGNAL, 1L);
    set(CURLOPT_HEADERFUNCTION, Transfer::on_header);
    set(CURLOPT_HEADERDATA, static_cast<void *>(transfer));
    set(CURLOPT_WRITEFUNCTION, Transfer::on_body);
    set(CURLOPT_WRITEDATA, static_cast<void *>(transfer));
    set(CURLOPT_OPENSOCKETFUNCTION, Transfer::on_open);
    set(CURLOPT_OPENSOCKETDATA, static_cast<void *>(transfer));

    set(CURLOPT_URL, wanted.url.c_str());
    set(CURLOPT_PROTOCOLS_STR, wanted.websocket ? "ws,wss" : "http,https");
    set(CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
    set(CURLOPT_FOLLOWLOCATION, wanted.redirects > 0 ? static_cast<long>(CURLFOLLOW_OBEYCODE) : 0L);
    set(CURLOPT_MAXREDIRS, static_cast<long>(wanted.redirects));
    // a WebSocket needs a connection of its own
    set(CURLOPT_HTTP_VERSION, static_cast<long>(wanted.http1 || wanted.websocket ? CURL_HTTP_VERSION_1_1 : CURL_HTTP_VERSION_2TLS));
    // rather share a connection that is just being made than open one more
    set(CURLOPT_PIPEWAIT, wanted.http1 || wanted.websocket || wanted.stream ? 0L : 1L);
    set(CURLOPT_PROXY, wanted.proxy.c_str());  // empty: also none of the environment
    set(CURLOPT_SUPPRESS_CONNECT_HEADERS, 1L);
    set(CURLOPT_TIMEOUT_MS, static_cast<long>(wanted.timeout_ms));
    set(CURLOPT_CONNECTTIMEOUT_MS, static_cast<long>(wanted.connect_timeout_ms));
    set(CURLOPT_IPRESOLVE, static_cast<long>(wanted.ip_version == 4   ? CURL_IPRESOLVE_V4
                                             : wanted.ip_version == 6 ? CURL_IPRESOLVE_V6
                                                                      : CURL_IPRESOLVE_WHATEVER));
    if (!wanted.dns.empty()) set(CURLOPT_DNS_SERVERS, wanted.dns.c_str());

#if defined(_WIN32)
    // Schannel refuses certificates whose revocation list is missing or offline, like the ones of an own CA
    set(CURLOPT_SSL_OPTIONS, static_cast<long>(CURLSSLOPT_REVOKE_BEST_EFFORT));
#endif
    if (!wanted.ca.empty()) {
        curl_blob blob{const_cast<char *>(wanted.ca.data()), wanted.ca.size(), CURL_BLOB_COPY};
        set(CURLOPT_CAINFO_BLOB, &blob);
    } else {
        static const std::string certificates = system_certificates();
        if (!certificates.empty()) set(CURLOPT_CAINFO, certificates.c_str());
    }

    if (wanted.websocket) {
        set(CURLOPT_WS_OPTIONS, static_cast<long>(CURLWS_RAW_MODE));
        set(CURLOPT_UPLOAD, 1L);
        set(CURLOPT_READFUNCTION, Transfer::on_send);
        set(CURLOPT_READDATA, static_cast<void *>(transfer));
        set(CURLOPT_TCP_KEEPALIVE, 1L);
        transfer->deadline(wanted.connect_timeout_ms);
    } else if (wanted.stream) {
        transfer->upload = std::make_unique<Upload>();
        set(CURLOPT_UPLOAD, 1L);
        set(CURLOPT_INFILESIZE_LARGE, wanted.body_size ? static_cast<curl_off_t>(*wanted.body_size) : static_cast<curl_off_t>(-1));
        set(CURLOPT_READFUNCTION, Transfer::on_upload);
        set(CURLOPT_READDATA, static_cast<void *>(transfer));
        // an old connection can turn out to be dead after a part of the body was sent, which can't be sent again
        set(CURLOPT_FRESH_CONNECT, 1L);
        if (wanted.method != "PUT") set(CURLOPT_CUSTOMREQUEST, wanted.method.c_str());
    } else if (wanted.method == "HEAD") {
        set(CURLOPT_NOBODY, 1L);
    } else {
        if (wanted.body) {
            set(CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(wanted.body->size()));
            set(CURLOPT_POSTFIELDS, wanted.body->data());
        } else if (wanted.method == "POST") {
            set(CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(0));
            set(CURLOPT_POSTFIELDS, "");
        }
        if (wanted.method != (wanted.body ? "POST" : "GET") && !(wanted.method == "POST" && !wanted.body)) {
            set(CURLOPT_CUSTOMREQUEST, wanted.method.c_str());
        }
    }

    List headers;
    bool has_type = false, has_accept = false, has_expect = false, wants_raw = false;
    for (const auto &[name, value] : wanted.headers) {
        has_type = has_type || same_name(name, "Content-Type");
        has_accept = has_accept || same_name(name, "Accept");
        has_expect = has_expect || same_name(name, "Expect");
        // a part of a compressed body can't be decoded
        wants_raw = wants_raw || same_name(name, "Accept-Encoding") || same_name(name, "Range");
        const bool blank = value.find_first_not_of(" \t") == std::string::npos;
        headers.add(blank ? name + ";" : name + ": " + value);
    }
    // what curl would add on its own
    if (!has_type) headers.add("Content-Type:");
    if (!has_accept) headers.add("Accept:");
    if (!has_expect) headers.add("Expect:");
    set(CURLOPT_HTTPHEADER, headers.head);
    if (wanted.websocket) {
        headers.add("Sec-WebSocket-Key: " + transfer->ws->key);
        if (wanted.compression) headers.add(std::string("Sec-WebSocket-Extensions: ") + ws::kOffer);
        set(CURLOPT_HTTPHEADER, headers.head);
    }
    if (!wants_raw && !wanted.websocket) set(CURLOPT_ACCEPT_ENCODING, "gzip, deflate");

    List connect;
    for (const std::string &rule : wanted.connect) connect.add(rule);
    if (connect.head != nullptr) set(CURLOPT_CONNECT_TO, connect.head);

    if (code != CURLE_OK) {
        finish(transfer, curl_easy_strerror(code));
        drop_if_idle(pool);
        return;
    }

    transfer->pool = pool;
    pool->active += 1;
    if (const CURLMcode added = curl_multi_add_handle(pool->multi, easy); added != CURLM_OK) finish(transfer, curl_multi_strerror(added));
}

bool Http::resume(Id id) {
    const auto found = transfers_.find(id);
    if (found == transfers_.end()) return false;
    Transfer &transfer = *found->second;
    transfer.resting = false;
    transfer.waiting = false;
    if (transfer.easy != nullptr) curl_easy_pause(transfer.easy, CURLPAUSE_CONT);
    if (transfer.pool != nullptr) transfer.pool->wake_all();
    return true;
}

Http::Transfer *Http::find_open(Id id) {
    const auto found = transfers_.find(id);
    if (found == transfers_.end() || found->second->ws == nullptr) return nullptr;
    const WebSocket &ws = *found->second->ws;
    return ws.open && !ws.closing && !ws.done ? found->second.get() : nullptr;
}

bool Http::send_body(Id id, std::string data) {
    const auto found = transfers_.find(id);
    if (found == transfers_.end() || found->second->upload == nullptr || found->second->pool == nullptr) return false;
    found->second->upload->queue.push_back(std::move(data));
    found->second->pool->wake.push_back(id);
    found->second->pool->wake_all();
    return true;
}

void Http::end_body(Id id) {
    const auto found = transfers_.find(id);
    if (found == transfers_.end() || found->second->upload == nullptr || found->second->pool == nullptr) return;
    found->second->upload->ended = true;
    found->second->pool->wake.push_back(id);
    found->second->pool->wake_all();
}

bool Http::send(Id id, std::string data, bool binary) {
    Transfer *transfer = find_open(id);
    if (transfer == nullptr) return false;
    std::string frame = transfer->ws->encoder.message(data, binary);
    if (frame.empty()) {
        transfer->fail_socket(1011, "out of memory");
        transfer->pool->wake_all();
        return false;
    }
    transfer->queue_frame(std::move(frame), data.size());
    transfer->pool->wake_all();
    return true;
}

void Http::close(Id id, int code, const std::string &reason) {
    Transfer *transfer = find_open(id);
    if (transfer == nullptr) return;
    transfer->queue_close(code, reason);
    transfer->deadline(WebSocket::kCloseMs);
    transfer->pool->wake_all();
}

bool Http::cancel(Id id) {
    const auto found = transfers_.find(id);
    if (found == transfers_.end()) return false;
    if (found->second->ws != nullptr) found->second->ws->aborted = true;
    finish(found->second.get(), {});
    return true;
}

void Http::collect(Pool *pool) {
    int left = 0;
    // one more user, so finish() can't delete the pool inside of the loop
    pool->active += 1;
    while (const CURLMsg *message = curl_multi_info_read(pool->multi, &left)) {
        if (message->msg != CURLMSG_DONE) continue;
        const CURLcode code = message->data.result;
        void *pointer = nullptr;
        curl_easy_getinfo(message->easy_handle, CURLINFO_PRIVATE, &pointer);
        auto *transfer = static_cast<Transfer *>(pointer);

        std::string error;
        if (code != CURLE_OK) {
            if (transfer->too_large) error = "the response is larger than " + std::to_string(transfer->request.max_size) + " bytes";
            else if (transfer->blocked && code == CURLE_COULDNT_CONNECT) {
                error = "the address is not public";
                if (transfer->request.restricted && !transfer->request.public_only) error += ", on this computer and in the home network clients reach only the ports 27005, 27015-27030 and 27080-27099";
            } else error = transfer->error[0] != '\0' ? transfer->error : curl_easy_strerror(code);
        } else if (!transfer->responded && transfer->ws == nullptr) {
            emit_response(transfer);
        }
        finish(transfer, std::move(error));
    }
    pool->active -= 1;
    drop_if_idle(pool);
}

void Http::emit_response(Transfer *transfer) {
    transfer->responded = true;
    long status = 0;
    const char *url = nullptr, *address = nullptr;
    curl_easy_getinfo(transfer->easy, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_getinfo(transfer->easy, CURLINFO_EFFECTIVE_URL, &url);
    curl_easy_getinfo(transfer->easy, CURLINFO_PRIMARY_IP, &address);

    Event event{Event::Type::Response};
    event.id = transfer->id;
    event.port = static_cast<int>(status);
    event.data = std::move(transfer->headers);
    event.url = url == nullptr ? "" : url;
    event.address = address == nullptr ? "" : address;
    emit_(std::move(event));
}

void Http::finish(Transfer *transfer, std::string error) {
    Event event{Event::Type::Close};
    event.id = transfer->id;
    event.data = std::move(error);
    if (const WebSocket *ws = transfer->ws.get(); ws != nullptr && !ws->aborted) {
        event.port = ws->code;
        if (ws->done) {
            event.data = ws->error;
            event.url = ws->reason;
        } else if (event.data.empty()) {
            event.data = "the connection ended without a close frame";
        }
    }

    Pool *pool = transfer->pool;
    transfers_.erase(transfer->id);
    emit_(std::move(event));
    if (pool != nullptr) {
        pool->active -= 1;
        drop_if_idle(pool);
    }
}

// The usual pool keeps its connections for the next request, the special ones go: there can be any number of them.
void Http::drop_if_idle(Pool *pool) {
    if (pool->active == 0 && !pool->key.empty()) pools_.erase(std::string(pool->key));
}

}  // namespace lucid

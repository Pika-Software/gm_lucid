#pragma once

#include "runtime.hpp"

namespace lucid {

// `false` for loopback, private, link local, carrier, multicast, documentation and every other address that is not on the
// public internet, also if it is wrapped into an IPv6 one.
bool is_public(const sockaddr *address);

// An address of this computer, with the mask of its network.
struct Interface {
    sockaddr_storage address;
    sockaddr_storage mask;
};

// Ports of games made with Source and some more for local servers of developers, nothing usual listens there.
bool is_local_port(int port);

// What HttpRequest::restricted may connect to. `own` matters for public addresses: many computers have one, and with IPv6 the
// whole home network does. Both have only the local ports.
bool is_allowed(const sockaddr *address, const std::vector<Interface> &own);

// All requests of one Runtime, used by its loop thread only.
class Http {
public:
    using Emit = std::function<void(Event)>;
    static constexpr std::size_t kMaxRestricted = 1024;  // restricted requests and WebSockets at once

    Http(uv_loop_t *loop, Emit emit);
    ~Http();  // the handles close in the next turns of the loop
    Http(const Http &) = delete;
    Http &operator=(const Http &) = delete;

    void start(Id id, HttpRequest request, std::shared_ptr<Link> link);
    // `false` if the id is not a request.
    bool resume(Id id);
    bool cancel(Id id);
    // Of a request with `stream`. `false` if it is gone.
    bool send_body(Id id, std::string data);
    void end_body(Id id);
    // Of a WebSocket. Nothing happens if it is closing or gone, then `send` returns `false`.
    bool send(Id id, std::string data, bool binary);
    void close(Id id, int code, const std::string &reason);

private:
    struct Pool;
    struct Transfer;
    struct WebSocket;
    struct Upload;

    Transfer *find_open(Id id);
    Pool *pool_for(const HttpRequest &request);
    void collect(Pool *pool);
    void finish(Transfer *transfer, std::string error);
    void emit_response(Transfer *transfer);
    void drop_if_idle(Pool *pool);
    const std::vector<Interface> &interfaces();

    uv_loop_t *loop_;
    Emit emit_;
    std::string error_;  // of the global init
    std::vector<Interface> interfaces_;
    std::uint64_t interfaces_until_ = 0;
    std::unordered_map<Id, std::unique_ptr<Transfer>> transfers_;
    std::unordered_map<std::string, std::unique_ptr<Pool>> pools_;
};

}  // namespace lucid

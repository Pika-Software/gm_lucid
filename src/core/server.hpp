#pragma once

#include "runtime.hpp"
#include "websocket.hpp"

#include <unordered_set>

namespace lucid {

// All HTTP servers of one Runtime with their WebSockets, used by its loop thread only. HTTP/1.1 and 1.0 without TLS.
// Every request that Lua got has an id, which ends with exactly one Close event. After accept() it is a WebSocket.
class HttpServer {
public:
    using Emit = std::function<void(Event)>;
    using NextId = std::function<Id()>;

    // of bodies that are received or not answered yet, all requests together. More are answered with 503
    static constexpr std::size_t kMaxBuffered = 256 * 1024 * 1024;
    // what may follow a request before its answer
    static constexpr std::size_t kMaxPending = 64 * 1024;

    HttpServer(uv_loop_t *loop, Emit emit, NextId next_id);
    ~HttpServer();  // the handles close in the next turns of the loop
    HttpServer(const HttpServer &) = delete;
    HttpServer &operator=(const HttpServer &) = delete;

    // Returns a status of libuv, `port` gets the one that was opened.
    int listen(Id id, const ServeOptions &options, int &port);
    void configure(Id id, const ServeOptions &options);

    // Everything below returns `false` if the id is nothing of a server.
    // `body` nothing: send_body() and end_body() follow, `size` is what comes then if it is known.
    bool respond(Id id, Response response);
    bool send_body(Id id, std::string &data);
    bool end_body(Id id);
    bool accept(Id id, Response response, bool compression, std::uint64_t max_size);
    bool send(Id id, std::string &data, bool binary);
    bool close(Id id, int code, const std::string &reason);
    bool resume(Id id);
    // Of a listener: requests that run go on, all other connections end. Else the connection ends at once.
    bool cancel(Id id);

private:
    struct Listener;
    struct Connection;

    Connection *find(Id id);
    void on_connection(Listener *listener);

    uv_loop_t *loop_;
    Emit emit_;
    NextId next_id_;
    std::vector<char> buffer_;
    std::size_t buffered_ = 0;
    std::unordered_map<Id, Listener *> listeners_;
    std::unordered_map<Id, Connection *> requests_;
    std::unordered_set<Connection *> connections_;  // without closed ones, these delete themselves
};

// What a status, name or value of a header may not be. Returns the error or nothing.
std::string check_response(const Response &response);

}  // namespace lucid

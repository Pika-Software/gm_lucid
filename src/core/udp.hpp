#pragma once

#include "runtime.hpp"

namespace lucid {

// UDP sockets, used by the loop thread of one Runtime only.
class Udp {
public:
    using Emit = std::function<void(Event)>;

    Udp(uv_loop_t *loop, Emit emit) : loop_(loop), emit_(std::move(emit)) {}
    ~Udp();  // the handles close in the next turns of the loop
    Udp(const Udp &) = delete;
    Udp &operator=(const Udp &) = delete;

    ListenResult open(Id id, const UdpOptions &options, std::shared_ptr<Link> link);
    // Takes `data.size()` from Link::unsent when it is gone, sent or not. `false` if there is no such socket.
    bool send(Id id, const sockaddr_storage &address, std::string data);
    bool stop(Id id);

private:
    struct Socket;

    void receive(Socket *socket, ssize_t size, const uv_buf_t *buffer, const sockaddr *from, unsigned flags);

    uv_loop_t *loop_;
    Emit emit_;
    std::vector<char> buffer_ = std::vector<char>(64 * 1024);
    std::unordered_map<Id, Socket *> sockets_;
};

}  // namespace lucid

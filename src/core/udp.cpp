#include "udp.hpp"

#include "net.hpp"

#include <cstring>

namespace lucid {

struct Udp::Socket {
    uv_udp_t handle{};
    Udp *owner = nullptr;
    Id id = 0;
    std::shared_ptr<Link> link;
    bool v6 = false;
};

namespace {

struct Send {
    uv_udp_send_t request{};
    std::string data;
    std::shared_ptr<Link> link;
};

}  // namespace

Udp::~Udp() {
    while (!sockets_.empty()) stop(sockets_.begin()->first);
}

ListenResult Udp::open(Id id, const UdpOptions &options, std::shared_ptr<Link> link) {
    ListenResult result;
    sockaddr_storage address{};
    int status = to_address(options.host, options.port, address);
    if (status != 0) {
        result.error = describe(status);
        return result;
    }
    auto *socket = new Socket;
    socket->handle.data = socket;
    socket->owner = this;
    socket->id = id;
    socket->link = std::move(link);
    socket->v6 = address.ss_family == AF_INET6;
    uv_udp_init(loop_, &socket->handle);
    status = uv_udp_bind(&socket->handle, reinterpret_cast<const sockaddr *>(&address), options.reuse ? static_cast<unsigned>(UV_UDP_REUSEADDR) : 0u);
    if (status == 0 && options.broadcast) status = uv_udp_set_broadcast(&socket->handle, 1);
    for (const std::string &group : options.groups) {
        if (status == 0) status = uv_udp_set_membership(&socket->handle, group.c_str(), nullptr, UV_JOIN_GROUP);
    }
#if defined(__APPLE__)
    // there the buffer is also the limit of one datagram, 9216 bytes if nobody asks for more
    if (status == 0) {
        int room = 2 * static_cast<int>(Runtime::kMaxDatagram);
        uv_send_buffer_size(reinterpret_cast<uv_handle_t *>(&socket->handle), &room);
    }
#endif
    if (status == 0) {
        status = uv_udp_recv_start(&socket->handle, [](uv_handle_t *handle, std::size_t, uv_buf_t *buffer) {
            // one datagram after another, so all sockets share it
            auto &shared = static_cast<Socket *>(handle->data)->owner->buffer_;
            *buffer = uv_buf_init(shared.data(), static_cast<unsigned int>(shared.size()));
        }, [](uv_udp_t *handle, ssize_t size, const uv_buf_t *buffer, const sockaddr *from, unsigned flags) {
            auto *receiver = static_cast<Socket *>(handle->data);
            receiver->owner->receive(receiver, size, buffer, from, flags);
        });
    }
    if (status != 0) {
        uv_close(reinterpret_cast<uv_handle_t *>(&socket->handle), [](uv_handle_t *handle) { delete static_cast<Socket *>(handle->data); });
        result.error = describe(status);
        return result;
    }
    sockets_.emplace(id, socket);
    sockaddr_storage bound{};
    int size = sizeof(bound);
    uv_udp_getsockname(&socket->handle, reinterpret_cast<sockaddr *>(&bound), &size);
    result.id = id;
    result.port = from_address(bound).second;
    return result;
}

void Udp::receive(Socket *socket, ssize_t size, const uv_buf_t *buffer, const sockaddr *from, unsigned flags) {
    // An error is about an earlier datagram that nobody took. Half of a datagram is of no use.
    if (size < 0 || from == nullptr || (flags & UV_UDP_PARTIAL) != 0) return;
    Event event{Event::Type::Datagram};
    // nobody can make the sender wait: what Lua does not take in time is lost, as on the way
    const std::size_t weight = static_cast<std::size_t>(size) + 64;
    if (socket->link->unread + weight > Runtime::kMaxUnread) return;
    sockaddr_storage address{};
    std::memcpy(&address, from, from->sa_family == AF_INET6 ? sizeof(sockaddr_in6) : sizeof(sockaddr_in));
    auto [name, port] = from_address(address);
    event.id = socket->id;
    event.data.assign(buffer->base, static_cast<std::size_t>(size));
    event.address = std::move(name);
    event.port = port;
    event.link = socket->link;
    socket->link->unread += weight;
    emit_(std::move(event));
}

bool Udp::send(Id id, const sockaddr_storage &given, std::string data) {
    const auto found = sockets_.find(id);
    if (found == sockets_.end()) return false;
    Socket *socket = found->second;
    sockaddr_storage address = given;
    if (socket->v6 && address.ss_family == AF_INET) {
        // the same socket has both
        const auto in4 = *reinterpret_cast<const sockaddr_in *>(&given);
        address = {};
        auto *in6 = reinterpret_cast<sockaddr_in6 *>(&address);
        in6->sin6_family = AF_INET6;
        in6->sin6_port = in4.sin_port;
        auto *ip = reinterpret_cast<std::uint8_t *>(&in6->sin6_addr);
        ip[10] = ip[11] = 0xFF;
        std::memcpy(ip + 12, &in4.sin_addr, 4);
    }
    auto *send = new Send;
    send->request.data = send;
    send->data = std::move(data);
    send->link = socket->link;
    const uv_buf_t buffer = uv_buf_init(send->data.data(), static_cast<unsigned int>(send->data.size()));
    // it goes out at once if nothing waits before it
    const int status = uv_udp_send(&send->request, &socket->handle, &buffer, 1, reinterpret_cast<const sockaddr *>(&address), [](uv_udp_send_t *request, int) {
        const std::unique_ptr<Send> done(static_cast<Send *>(request->data));
        done->link->unsent -= done->data.size();
    });
    if (status != 0) {
        send->link->unsent -= send->data.size();
        delete send;
    }
    return true;
}

bool Udp::stop(Id id) {
    const auto found = sockets_.find(id);
    if (found == sockets_.end()) return false;
    Socket *socket = found->second;
    sockets_.erase(found);
    uv_close(reinterpret_cast<uv_handle_t *>(&socket->handle), [](uv_handle_t *handle) { delete static_cast<Socket *>(handle->data); });
    Event event{Event::Type::Close};
    event.id = id;
    emit_(std::move(event));
    return true;
}

}  // namespace lucid

#include "net.hpp"

#include <algorithm>
#include <memory>
#include <vector>

namespace lucid {

std::string describe(int status) { return std::string(uv_strerror(status)) + " (" + uv_err_name(status) + ")"; }

int to_address(const std::string &host, int port, sockaddr_storage &out) {
    const char *name = host == "localhost" ? "127.0.0.1" : host.c_str();
    if (uv_ip4_addr(name, port, reinterpret_cast<sockaddr_in *>(&out)) == 0) return 0;
    return uv_ip6_addr(name, port, reinterpret_cast<sockaddr_in6 *>(&out));
}

std::pair<std::string, int> from_address(const sockaddr_storage &address) {
    char name[INET6_ADDRSTRLEN] = {};
    if (address.ss_family == AF_INET6) {
        const auto *in6 = reinterpret_cast<const sockaddr_in6 *>(&address);
        uv_ip6_name(in6, name, sizeof(name));
        std::string text = name;
        if (text.compare(0, 7, "::ffff:") == 0 && text.find('.') != std::string::npos) text.erase(0, 7);
        return {std::move(text), ntohs(in6->sin6_port)};
    }
    const auto *in4 = reinterpret_cast<const sockaddr_in *>(&address);
    uv_ip4_name(in4, name, sizeof(name));
    return {name, ntohs(in4->sin_port)};
}

std::pair<std::string, int> peer_of(const uv_tcp_t *tcp) {
    sockaddr_storage address{};
    int size = sizeof(address);
    if (uv_tcp_getpeername(tcp, reinterpret_cast<sockaddr *>(&address), &size) != 0) return {"", 0};
    return from_address(address);
}

std::pair<std::string, int> local_of(const uv_tcp_t *tcp) {
    sockaddr_storage address{};
    int size = sizeof(address);
    if (uv_tcp_getsockname(tcp, reinterpret_cast<sockaddr *>(&address), &size) != 0) return {"", 0};
    return from_address(address);
}

int write_all(uv_stream_t *stream, std::string data, std::function<void(int code)> done) {
    constexpr std::size_t kPiece = 64 * 1024;
    struct Write {
        std::string data;
        std::function<void(int code)> done;
        std::vector<uv_write_t> requests;
        std::size_t waiting = 0;
        int error = 0;
    };
    auto write = std::make_unique<Write>();
    write->data = std::move(data);
    write->done = std::move(done);
    write->requests.resize(std::max<std::size_t>(1, (write->data.size() + kPiece - 1) / kPiece));
    for (std::size_t i = 0; i < write->requests.size(); ++i) {
        const std::size_t start = i * kPiece;
        const uv_buf_t buffer = uv_buf_init(write->data.data() + start, static_cast<unsigned int>(std::min(kPiece, write->data.size() - start)));
        write->requests[i].data = write.get();
        const int status = uv_write(&write->requests[i], stream, &buffer, 1, [](uv_write_t *request, int code) {
            auto *owner = static_cast<Write *>(request->data);
            // on Windows also what a peer that is gone causes. Who closed the stream does not care about the code.
            if (code == UV_ECANCELED) code = UV_ECONNRESET;
            if (owner->error == 0) owner->error = code;
            if (--owner->waiting != 0) return;
            const std::unique_ptr<Write> last(owner);
            last->done(last->error);
        });
        if (status != 0) {
            if (write->waiting == 0) return status;
            write->error = status;
            break;
        }
        ++write->waiting;
    }
    write.release();  // the last callback deletes it
    return 0;
}

}  // namespace lucid

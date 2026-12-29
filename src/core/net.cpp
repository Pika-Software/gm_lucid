#include "net.hpp"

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

}  // namespace lucid

#pragma once

#include <uv.h>

#include <string>
#include <utility>

namespace lucid {

std::string describe(int status);  // an error of libuv
// Only addresses and `localhost`, no lookup. Returns a status of libuv.
int to_address(const std::string &host, int port, sockaddr_storage &out);
// IPv4 addresses inside of IPv6 ones come as IPv4.
std::pair<std::string, int> from_address(const sockaddr_storage &address);
std::pair<std::string, int> peer_of(const uv_tcp_t *tcp);
std::pair<std::string, int> local_of(const uv_tcp_t *tcp);

}  // namespace lucid

#pragma once

#include <uv.h>

#include <functional>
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
// Writes in pieces: for Windows one buffer is one operation, so nobody could see whether the peer takes a large one.
// Calls `done` once, after the last piece, with the first error. Not at all if the returned status is not 0.
int write_all(uv_stream_t *stream, std::string data, std::function<void(int code)> done);

}  // namespace lucid

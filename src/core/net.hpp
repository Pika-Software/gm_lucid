#pragma once

#include <uv.h>

#include <cstddef>
#include <deque>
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

// What a stream still has to send. libuv only gets a little at a time: Windows tells nothing about its writes before all
// of them are done, so nobody could see whether the peer takes a large answer.
// Lives as long as the handle: until the callback of uv_close.
class Outbox {
public:
    using Done = std::function<void(int code)>;

    explicit Outbox(uv_stream_t *stream) : stream_(stream) {}
    Outbox(const Outbox &) = delete;
    Outbox &operator=(const Outbox &) = delete;

    // `done` comes once and never from inside of this call, also if the stream is closed before. If the returned status is
    // not 0 it does not come.
    int write(std::string data, Done done);
    // Tells the peer that nothing more comes, after everything that is written. The same rules for `done`, but it does not
    // come if the stream is closed before its turn.
    int shutdown(Done done);
    std::size_t queued() const;  // bytes that are not sent

private:
    struct Item {
        std::string data;
        Done done;
        std::size_t given = 0;    // bytes that libuv got
        std::size_t waiting = 0;  // pieces that libuv has
        bool complete = false;    // it got all of them
    };
    struct Piece;

    void feed();
    int start_shutdown();
    void written(Item &item, std::size_t size, int code);

    uv_stream_t *stream_;
    std::deque<Item> items_;
    std::size_t next_ = 0;    // the first item that is not complete
    std::size_t left_ = 0;    // bytes that libuv did not get
    std::size_t given_ = 0;   // bytes of pieces that libuv has
    std::size_t pieces_ = 0;  // there is always one if there are items
    int error_ = 0;
    uv_shutdown_t request_{};
    Done shut_;
    bool shutting_ = false;  // waits for its turn
};

}  // namespace lucid

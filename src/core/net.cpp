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

struct Outbox::Piece {
    uv_write_t request{};
    Outbox *outbox;
    Item *item;  // a deque does not move its items
    std::size_t size;
};

namespace {

constexpr std::size_t kPiece = 64 * 1024;
constexpr std::size_t kMostGiven = 4 * kPiece;  // more is not faster on Windows, less is

}  // namespace

std::size_t Outbox::queued() const { return left_ + uv_stream_get_write_queue_size(stream_); }

int Outbox::write(std::string data, Done done) {
    if (error_ != 0) return error_;
    left_ += data.size();
    items_.push_back({std::move(data), std::move(done)});
    feed();
    if (error_ == 0 || pieces_ != 0) return 0;
    // nothing is on the way, so this is the only one
    items_.clear();
    next_ = 0;
    left_ = 0;
    return error_;
}

void Outbox::feed() {
    while (error_ == 0 && next_ < items_.size() && given_ < kMostGiven && uv_is_closing(reinterpret_cast<uv_handle_t *>(stream_)) == 0) {
        Item &item = items_[next_];
        const std::size_t size = std::min(kPiece, item.data.size() - item.given);
        auto piece = std::make_unique<Piece>();
        piece->request.data = piece.get();
        piece->outbox = this;
        piece->item = &item;
        piece->size = size;
        const uv_buf_t buffer = uv_buf_init(item.data.data() + item.given, static_cast<unsigned int>(size));
        const int status = uv_write(&piece->request, stream_, &buffer, 1, [](uv_write_t *request, int code) {
            const std::unique_ptr<Piece> written(static_cast<Piece *>(request->data));
            written->outbox->written(*written->item, written->size, code);
        });
        if (status != 0) {
            error_ = status;
            return;
        }
        piece.release();  // the callback deletes it
        ++pieces_;
        ++item.waiting;
        item.given += size;
        given_ += size;
        left_ -= size;
        if (item.given == item.data.size()) {
            item.complete = true;
            ++next_;
        }
    }
}

void Outbox::written(Item &item, std::size_t size, int code) {
    --pieces_;
    --item.waiting;
    given_ -= size;
    // On Windows a peer that is gone is also "canceled". Who closed the stream does not care about the code.
    if (code == UV_ECANCELED) code = UV_ECONNRESET;
    if (error_ == 0) error_ = code;
    feed();

    // First everything here gets right: what is called can write again or close the stream.
    std::vector<Done> finished;
    const bool over = pieces_ == 0 && (error_ != 0 || uv_is_closing(reinterpret_cast<uv_handle_t *>(stream_)) != 0);
    if (over && error_ == 0) error_ = UV_ECONNRESET;
    while (!items_.empty() && (over || (items_.front().complete && items_.front().waiting == 0))) {
        finished.push_back(std::move(items_.front().done));
        items_.pop_front();
        if (next_ != 0) --next_;
    }
    if (over) left_ = 0;
    const int error = error_;
    Done shut;
    if (shutting_ && next_ == items_.size() && uv_is_closing(reinterpret_cast<uv_handle_t *>(stream_)) == 0) {
        shutting_ = false;
        const int status = error != 0 ? error : start_shutdown();
        if (status != 0) {
            shut = std::move(shut_);
            code = status;
        }
    }
    for (const Done &done : finished) done(error);
    if (shut) shut(code);
}

int Outbox::shutdown(Done done) {
    if (error_ != 0) return error_;
    shut_ = std::move(done);
    if (next_ < items_.size()) {
        shutting_ = true;
        return 0;
    }
    return start_shutdown();
}

int Outbox::start_shutdown() {
    request_.data = this;
    return uv_shutdown(&request_, stream_, [](uv_shutdown_t *request, int code) {
        const Done done = std::move(static_cast<Outbox *>(request->data)->shut_);
        done(code);
    });
}

}  // namespace lucid

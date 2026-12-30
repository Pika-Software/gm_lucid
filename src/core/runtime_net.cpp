#include "runtime.hpp"

#include "net.hpp"
#include "udp.hpp"

#include <future>
#include <utility>

// The part of Runtime for UDP and DNS.
namespace lucid {

ListenResult Runtime::open_udp(UdpOptions options) {
    std::promise<ListenResult> promise;
    auto future = promise.get_future();
    const Id id = next_id_++;
    auto link = std::make_shared<Link>();
    post([this, id, link, options = std::move(options), &promise] {
        if (udp_ == nullptr) udp_ = std::make_unique<Udp>(&loop_, [this](Event event) { emit(std::move(event)); });
        promise.set_value(udp_->open(id, options, link));
    });
    ListenResult result = future.get();
    if (result.id != 0) known_.emplace(id, Known{std::move(link)});
    return result;
}

bool Runtime::send_to(Id id, const std::string &address, int port, std::string data) {
    const Known *known = usable(id);
    sockaddr_storage to{};
    if (known == nullptr || known->link == nullptr || data.size() > kMaxDatagram || to_address(address, port, to) != 0) return false;
    if (known->link->unsent + data.size() > kMaxUnread) return false;
    known->link->unsent += data.size();
    post([this, id, to, link = known->link, data = std::move(data)]() mutable {
        const std::size_t size = data.size();
        if (udp_ != nullptr && udp_->send(id, to, std::move(data))) return;
        link->unsent -= size;
    });
    return true;
}

dns::Resolver &Runtime::resolver() {
    if (resolver_ == nullptr) resolver_ = std::make_unique<dns::Resolver>();
    return *resolver_;
}

namespace {

// Of any thread.
template <typename Emit>
dns::Done answer(Id id, Emit emit) {
    return [id, emit](dns::Reply reply) {
        Event event{Event::Type::Result};
        event.id = id;
        event.failed = !reply.error.empty();
        if (event.failed) event.data = std::move(reply.error);
        else event.dns = std::make_shared<dns::Reply>(std::move(reply));
        emit(std::move(event));
    };
}

}  // namespace

Id Runtime::query_dns(std::string name, int type, std::string servers) {
    if (lookups_.size() >= limits_.lookups) return 0;
    const Id id = next_id_++;
    lookups_.insert(id);
    known_.emplace(id, Known{});
    post([this, id, type, name = std::move(name), servers = std::move(servers)] {
        resolver().query(name, type, servers, limits_.network, answer(id, [this](Event event) { emit(std::move(event)); }));
    });
    return id;
}

Id Runtime::lookup_dns(std::string host, int family) {
    if (lookups_.size() >= limits_.lookups) return 0;
    const Id id = next_id_++;
    lookups_.insert(id);
    known_.emplace(id, Known{});
    post([this, id, family, host = std::move(host)] {
        resolver().lookup(host, 0, family, limits_.network, answer(id, [this](Event event) { emit(std::move(event)); }));
    });
    return id;
}

}  // namespace lucid

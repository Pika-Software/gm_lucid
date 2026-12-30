#pragma once

#include <uv.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

struct ares_channeldata;

// Questions to DNS servers and names of computers, with c-ares: unlike the functions of the system nothing of it holds up the end.
namespace lucid::dns {

struct Record {
    std::string name;  // lower case, without the last dot
    int type = 0;
    std::uint32_t ttl = 0;
    std::string data;  // as in a zone file, unknown types as in RFC 3597
};

struct Reply {
    std::string error;  // not empty: no server answered, nothing else is set
    int rcode = 0;
    bool truncated = false;
    std::vector<Record> answers, authority;
    std::vector<sockaddr_storage> addresses;  // of lookup()
};
using Done = std::function<void(Reply reply)>;

// Reads an answer as it comes from a server.
Reply parse(std::string_view message, bool public_only = false);

// Whether the name is the reversed address of a computer that is not on the internet, or of a whole network.
bool is_private_name(const std::string &name);

// Used by one thread.
class Resolver {
public:
    Resolver();
    // Answers everything that still waits with an error.
    ~Resolver();
    Resolver(const Resolver &) = delete;
    Resolver &operator=(const Resolver &) = delete;

    // `servers` is "address[:port],...", empty for the ones of the system. `done` can be called by any thread, once.
    // With `public_only` addresses at home are left out.
    void query(const std::string &name, int type, const std::string &servers, bool public_only, Done done);
    // Like programs do it: also names of the hosts file. `family` is 4, 6 or 0 for both.
    void lookup(const std::string &host, int port, int family, bool public_only, Done done);

private:
    struct Close {
        void operator()(ares_channeldata *channel) const;
    };
    using Channel = std::unique_ptr<ares_channeldata, Close>;

    ares_channeldata *channel(const std::string &servers, std::string &error);

    std::unordered_map<std::string, Channel> channels_;
};

}  // namespace lucid::dns

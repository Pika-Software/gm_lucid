#include "dns.hpp"

#include "http.hpp"
#include "net.hpp"
#include "text.hpp"

#include <ares.h>
#include <ares_dns_record.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string_view>
#include <utility>

namespace lucid::dns {
namespace {

constexpr std::size_t kMaxChannels = 16;

std::string quoted(std::string_view text) {
    std::string out = "\"";
    for (const char c : text) {
        const auto byte = static_cast<unsigned char>(c);
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (byte < 32 || byte > 126) {
            char code[8];
            std::snprintf(code, sizeof(code), "\\%03u", static_cast<unsigned>(byte));
            out += code;
        } else {
            out += c;
        }
    }
    return out + '"';
}

std::string hex(std::string_view bytes) {
    std::string out;
    for (const char c : bytes) {
        out += "0123456789ABCDEF"[static_cast<unsigned char>(c) >> 4];
        out += "0123456789ABCDEF"[c & 15];
    }
    return out;
}

std::string base64(std::string_view bytes) {
    static constexpr char kDigits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (std::size_t i = 0; i < bytes.size(); i += 3) {
        std::uint32_t value = 0;
        const std::size_t count = std::min<std::size_t>(3, bytes.size() - i);
        for (std::size_t k = 0; k < 3; ++k) value = value << 8 | (k < count ? static_cast<unsigned char>(bytes[i + k]) : 0u);
        for (std::size_t k = 0; k < 4; ++k) out += k <= count ? kDigits[value >> (18 - 6 * k) & 63] : '=';
    }
    return out;
}

// Names in data are absolute.
std::string absolute(const char *name) {
    std::string out = name == nullptr ? "" : name;
    if (out.empty() || out.back() != '.') out += '.';
    return out;
}

// Reads the bytes of a type that c-ares does not know.
class Wire {
public:
    explicit Wire(std::string_view data) : left_(data) {}
    bool failed() const { return failed_; }

    std::uint32_t number(std::size_t size) {
        std::uint32_t value = 0;
        for (const char c : take(size)) value = value << 8 | static_cast<unsigned char>(c);
        return value;
    }
    std::string text(std::size_t size) { return std::to_string(number(size)); }
    std::string name() {
        std::string out;
        while (!failed_) {
            const std::size_t size = number(1);
            if (size == 0) break;
            if (size > 63) failed_ = true;
            for (const char c : take(size)) {
                const auto byte = static_cast<unsigned char>(c);
                if (byte <= 32 || byte > 126 || c == '.' || c == '\\') failed_ = true;  // then all of it is written as bytes
                out += c;
            }
            out += '.';
        }
        return out.empty() ? "." : out;
    }
    std::string_view rest() { return take(left_.size()); }

private:
    std::string_view take(std::size_t size) {
        if (size > left_.size()) failed_ = true;
        const auto out = left_.substr(0, failed_ ? 0 : size);
        left_.remove_prefix(out.size());
        return out;
    }

    std::string_view left_;
    bool failed_ = false;
};

const char *type_name(std::uint32_t type) {
    switch (type) {
    case 43: return "DS";
    case 44: return "SSHFP";
    case 46: return "RRSIG";
    case 47: return "NSEC";
    case 48: return "DNSKEY";
    case 50: return "NSEC3";
    case 51: return "NSEC3PARAM";
    case 59: return "CDS";
    case 60: return "CDNSKEY";
    default: return ares_dns_rec_type_tostr(static_cast<ares_dns_rec_type_t>(type));
    }
}

// 20240131235959, without the calendar of the system.
std::string date(std::uint32_t seconds) {
    const std::uint32_t z = seconds / 86400 + 719468, era = z / 146097, doe = z - era * 146097;
    const std::uint32_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const std::uint32_t mp = (5 * doy + 2) / 153, day = doy - (153 * mp + 2) / 5 + 1, month = mp < 10 ? mp + 3 : mp - 9;
    const std::uint32_t year = yoe + era * 400 + (month <= 2 ? 1 : 0), rest = seconds % 86400;
    char out[32];
    std::snprintf(out, sizeof(out), "%04u%02u%02u%02u%02u%02u", year % 10000, month % 100, day % 100, rest / 3600 % 100, rest / 60 % 60, rest % 60);
    return out;
}

std::string raw(std::uint32_t type, std::string_view data) {
    Wire wire(data);
    std::string out;
    switch (type) {
    case 43:  // DS
    case 59:
        out = wire.text(2) + ' ';
        out += wire.text(1) + ' ';
        out += wire.text(1) + ' ';
        out += hex(wire.rest());
        break;
    case 44:  // SSHFP
        out = wire.text(1) + ' ';
        out += wire.text(1) + ' ';
        out += hex(wire.rest());
        break;
    case 46: {  // RRSIG
        const std::uint32_t covered = wire.number(2);
        const char *name = type_name(covered);
        out = (name == nullptr || std::strcmp(name, "UNKNOWN") == 0 ? "TYPE" + std::to_string(covered) : std::string(name)) + ' ';
        out += wire.text(1) + ' ';
        out += wire.text(1) + ' ';
        out += wire.text(4) + ' ';
        out += date(wire.number(4)) + ' ';
        out += date(wire.number(4)) + ' ';
        out += wire.text(2) + ' ';
        out += wire.name() + ' ';
        out += base64(wire.rest());
        break;
    }
    case 48:  // DNSKEY
    case 60:
        out = wire.text(2) + ' ';
        out += wire.text(1) + ' ';
        out += wire.text(1) + ' ';
        out += base64(wire.rest());
        break;
    default:
        return "\\# " + std::to_string(data.size()) + (data.empty() ? "" : " ") + hex(data);
    }
    return wire.failed() ? "\\# " + std::to_string(data.size()) + (data.empty() ? "" : " ") + hex(data) : out;
}

std::string_view binary(const ares_dns_rr_t *rr, ares_dns_rr_key_t key) {
    std::size_t size = 0;
    const unsigned char *data = ares_dns_rr_get_bin(rr, key, &size);
    return data == nullptr ? std::string_view() : std::string_view(reinterpret_cast<const char *>(data), size);
}

std::string address4(const void *ip) {
    char text[INET6_ADDRSTRLEN] = {};
    uv_inet_ntop(AF_INET, ip, text, sizeof(text));
    return text;
}
std::string address6(const void *ip) {
    char text[INET6_ADDRSTRLEN] = {};
    uv_inet_ntop(AF_INET6, ip, text, sizeof(text));
    return text;
}

// One parameter of SVCB and HTTPS, RFC 9460.
std::string parameter(int key, std::string_view value) {
    static constexpr const char *kNames[] = {"mandatory", "alpn", "no-default-alpn", "port", "ipv4hint", "ech", "ipv6hint", "dohpath"};
    const auto name_of = [](int k) { return k < static_cast<int>(std::size(kNames)) ? std::string(kNames[k]) : "key" + std::to_string(k); };
    std::string out;
    const auto add = [&](const std::string &part) { out += (out.empty() ? "" : ",") + part; };
    const auto plain = [&] { return name_of(key) + (value.empty() ? "" : "=" + quoted(value)); };
    switch (key) {
    case 0:
        if (value.size() % 2 != 0) return plain();
        for (std::size_t i = 0; i < value.size(); i += 2) add(name_of(static_cast<unsigned char>(value[i]) << 8 | static_cast<unsigned char>(value[i + 1])));
        break;
    case 1:
        for (std::size_t i = 0; i < value.size();) {
            const std::size_t size = static_cast<unsigned char>(value[i]);
            if (size > value.size() - i - 1) return plain();
            const std::string text = quoted(value.substr(i + 1, size));
            if (text.size() != size + 2 || text.find(',') != std::string::npos) return plain();
            add(text.substr(1, size));
            i += size + 1;
        }
        break;
    case 3:
        if (value.size() != 2) return plain();
        out = std::to_string(static_cast<unsigned char>(value[0]) << 8 | static_cast<unsigned char>(value[1]));
        break;
    case 4:
        if (value.size() % 4 != 0) return plain();
        for (std::size_t i = 0; i < value.size(); i += 4) add(address4(value.data() + i));
        break;
    case 5: out = base64(value); break;
    case 6:
        if (value.size() % 16 != 0) return plain();
        for (std::size_t i = 0; i < value.size(); i += 16) add(address6(value.data() + i));
        break;
    default: return plain();
    }
    return name_of(key) + (out.empty() ? "" : "=" + out);
}

std::string data_of(const ares_dns_rr_t *rr, ares_dns_rec_type_t type) {
    const auto name = [&](ares_dns_rr_key_t key) { return absolute(ares_dns_rr_get_str(rr, key)); };
    const auto text = [&](ares_dns_rr_key_t key) {
        const char *value = ares_dns_rr_get_str(rr, key);
        return quoted(value == nullptr ? "" : value);
    };
    const auto u8 = [&](ares_dns_rr_key_t key) { return std::to_string(ares_dns_rr_get_u8(rr, key)); };
    const auto u16 = [&](ares_dns_rr_key_t key) { return std::to_string(ares_dns_rr_get_u16(rr, key)); };
    const auto u32 = [&](ares_dns_rr_key_t key) { return std::to_string(ares_dns_rr_get_u32(rr, key)); };
    switch (type) {
    case ARES_REC_TYPE_A: return address4(ares_dns_rr_get_addr(rr, ARES_RR_A_ADDR));
    case ARES_REC_TYPE_AAAA: return address6(ares_dns_rr_get_addr6(rr, ARES_RR_AAAA_ADDR));
    case ARES_REC_TYPE_NS: return name(ARES_RR_NS_NSDNAME);
    case ARES_REC_TYPE_CNAME: return name(ARES_RR_CNAME_CNAME);
    case ARES_REC_TYPE_PTR: return name(ARES_RR_PTR_DNAME);
    case ARES_REC_TYPE_SOA:
        return name(ARES_RR_SOA_MNAME) + ' ' + name(ARES_RR_SOA_RNAME) + ' ' + u32(ARES_RR_SOA_SERIAL) + ' ' + u32(ARES_RR_SOA_REFRESH) + ' ' +
               u32(ARES_RR_SOA_RETRY) + ' ' + u32(ARES_RR_SOA_EXPIRE) + ' ' + u32(ARES_RR_SOA_MINIMUM);
    case ARES_REC_TYPE_HINFO: return text(ARES_RR_HINFO_CPU) + ' ' + text(ARES_RR_HINFO_OS);
    case ARES_REC_TYPE_MX: return u16(ARES_RR_MX_PREFERENCE) + ' ' + name(ARES_RR_MX_EXCHANGE);
    case ARES_REC_TYPE_TXT: {
        std::string out;
        const std::size_t count = ares_dns_rr_get_abin_cnt(rr, ARES_RR_TXT_DATA);
        for (std::size_t i = 0; i < count; ++i) {
            std::size_t size = 0;
            const unsigned char *data = ares_dns_rr_get_abin(rr, ARES_RR_TXT_DATA, i, &size);
            out += (i == 0 ? "" : " ") + quoted(data == nullptr ? std::string_view() : std::string_view(reinterpret_cast<const char *>(data), size));
        }
        return out;
    }
    case ARES_REC_TYPE_SRV: return u16(ARES_RR_SRV_PRIORITY) + ' ' + u16(ARES_RR_SRV_WEIGHT) + ' ' + u16(ARES_RR_SRV_PORT) + ' ' + name(ARES_RR_SRV_TARGET);
    case ARES_REC_TYPE_NAPTR:
        return u16(ARES_RR_NAPTR_ORDER) + ' ' + u16(ARES_RR_NAPTR_PREFERENCE) + ' ' + text(ARES_RR_NAPTR_FLAGS) + ' ' + text(ARES_RR_NAPTR_SERVICES) + ' ' +
               text(ARES_RR_NAPTR_REGEXP) + ' ' + name(ARES_RR_NAPTR_REPLACEMENT);
    case ARES_REC_TYPE_TLSA:
        return u8(ARES_RR_TLSA_CERT_USAGE) + ' ' + u8(ARES_RR_TLSA_SELECTOR) + ' ' + u8(ARES_RR_TLSA_MATCH) + ' ' + hex(binary(rr, ARES_RR_TLSA_DATA));
    case ARES_REC_TYPE_SVCB:
    case ARES_REC_TYPE_HTTPS: {
        const bool svcb = type == ARES_REC_TYPE_SVCB;
        const ares_dns_rr_key_t params = svcb ? ARES_RR_SVCB_PARAMS : ARES_RR_HTTPS_PARAMS;
        std::string out = u16(svcb ? ARES_RR_SVCB_PRIORITY : ARES_RR_HTTPS_PRIORITY) + ' ' + name(svcb ? ARES_RR_SVCB_TARGET : ARES_RR_HTTPS_TARGET);
        const std::size_t count = ares_dns_rr_get_opt_cnt(rr, params);
        for (std::size_t i = 0; i < count; ++i) {
            const unsigned char *data = nullptr;
            std::size_t size = 0;
            const int key = ares_dns_rr_get_opt(rr, params, i, &data, &size);
            out += ' ' + parameter(key, data == nullptr ? std::string_view() : std::string_view(reinterpret_cast<const char *>(data), size));
        }
        return out;
    }
    case ARES_REC_TYPE_URI: return u16(ARES_RR_URI_PRIORITY) + ' ' + u16(ARES_RR_URI_WEIGHT) + ' ' + text(ARES_RR_URI_TARGET);
    case ARES_REC_TYPE_CAA: {
        const char *tag = ares_dns_rr_get_str(rr, ARES_RR_CAA_TAG);
        return u8(ARES_RR_CAA_CRITICAL) + ' ' + (tag == nullptr ? "" : tag) + ' ' + quoted(binary(rr, ARES_RR_CAA_VALUE));
    }
    case ARES_REC_TYPE_RAW_RR: return raw(ares_dns_rr_get_u16(rr, ARES_RR_RAW_RR_TYPE), binary(rr, ARES_RR_RAW_RR_DATA));
    default: return "\\# 0";
    }
}

bool is_public_record(const ares_dns_rr_t *rr, ares_dns_rec_type_t type) {
    sockaddr_storage address{};
    if (type == ARES_REC_TYPE_A) {
        auto *in4 = reinterpret_cast<sockaddr_in *>(&address);
        in4->sin_family = AF_INET;
        std::memcpy(&in4->sin_addr, ares_dns_rr_get_addr(rr, ARES_RR_A_ADDR), 4);
    } else if (type == ARES_REC_TYPE_AAAA) {
        auto *in6 = reinterpret_cast<sockaddr_in6 *>(&address);
        in6->sin6_family = AF_INET6;
        std::memcpy(&in6->sin6_addr, ares_dns_rr_get_addr6(rr, ARES_RR_AAAA_ADDR), 16);
    } else {
        return true;
    }
    return is_public(reinterpret_cast<const sockaddr *>(&address));
}

std::vector<Record> section(const ares_dns_record_t *message, ares_dns_section_t part, bool public_only) {
    std::vector<Record> out;
    const std::size_t count = ares_dns_record_rr_cnt(message, part);
    for (std::size_t i = 0; i < count; ++i) {
        const ares_dns_rr_t *rr = ares_dns_record_rr_get_const(message, part, i);
        const ares_dns_rec_type_t type = ares_dns_rr_get_type(rr);
        if (type == ARES_REC_TYPE_OPT || (public_only && !is_public_record(rr, type))) continue;
        // a name of the internet can lead there
        if (public_only && is_private_name(ares_dns_rr_get_name(rr))) continue;
        Record record;
        const char *name = ares_dns_rr_get_name(rr);
        record.name = lower_text(name == nullptr ? "" : name);
        if (record.name.size() > 1 && record.name.back() == '.') record.name.pop_back();
        if (record.name.empty()) record.name = ".";
        record.type = type == ARES_REC_TYPE_RAW_RR ? ares_dns_rr_get_u16(rr, ARES_RR_RAW_RR_TYPE) : static_cast<int>(type);
        record.ttl = ares_dns_rr_get_ttl(rr);
        record.data = data_of(rr, type);
        out.push_back(std::move(record));
    }
    return out;
}

Reply read(const ares_dns_record_t *message, bool public_only) {
    Reply reply;
    reply.rcode = static_cast<int>(ares_dns_record_get_rcode(message));
    reply.truncated = (ares_dns_record_get_flags(message) & ARES_FLAG_TC) != 0;
    reply.answers = section(message, ARES_SECTION_ANSWER, public_only);
    reply.authority = section(message, ARES_SECTION_AUTHORITY, public_only);
    return reply;
}

struct Question {
    Done done;
    bool public_only = false;
    int port = 0;
};

}  // namespace

Reply parse(std::string_view message, bool public_only) {
    ares_dns_record_t *parsed = nullptr;
    const ares_status_t status = ares_dns_parse(reinterpret_cast<const unsigned char *>(message.data()), message.size(), 0, &parsed);
    Reply reply;
    if (status == ARES_SUCCESS) reply = read(parsed, public_only);
    else reply.error = ares_strerror(static_cast<int>(status));
    ares_dns_record_destroy(parsed);
    return reply;
}

bool is_private_name(const std::string &given) {
    std::string name = lower_text(given);
    while (!name.empty() && name.back() == '.') name.pop_back();
    const auto strip = [&](std::string_view end) {
        if (name.size() < end.size() || name.compare(name.size() - end.size(), end.size(), end) != 0) return false;
        name.resize(name.size() - end.size());
        return true;
    };
    const auto split = [&] {
        std::vector<std::string> parts(1);
        for (const char c : name) {
            if (c == '.') parts.emplace_back();
            else parts.back() += c;
        }
        std::reverse(parts.begin(), parts.end());
        return parts;
    };
    sockaddr_storage address{};
    std::string text;
    if (strip("in-addr.arpa")) {
        if (!name.empty() && name.back() == '.') name.pop_back();
        for (const std::string &part : split()) text += (text.empty() ? "" : ".") + part;
        return to_address(text, 0, address) != 0 || !is_public(reinterpret_cast<const sockaddr *>(&address));
    }
    if (strip("ip6.arpa")) {
        if (!name.empty() && name.back() == '.') name.pop_back();
        const auto parts = split();
        if (parts.size() != 32) return true;
        for (std::size_t i = 0; i < parts.size(); ++i) {
            if (parts[i].size() != 1) return true;
            text += (i % 4 == 0 && i != 0 ? ":" : "") + parts[i];
        }
        return to_address(text, 0, address) != 0 || !is_public(reinterpret_cast<const sockaddr *>(&address));
    }
    return false;
}

void Resolver::Close::operator()(ares_channeldata *channel) const { ares_destroy(channel); }

Resolver::Resolver() { ares_library_init(ARES_LIB_INIT_ALL); }

Resolver::~Resolver() {
    channels_.clear();
    ares_library_cleanup();
}

ares_channeldata *Resolver::channel(const std::string &servers, std::string &error) {
    if (const auto found = channels_.find(servers); found != channels_.end()) return found->second.get();
    if (channels_.size() >= kMaxChannels) {
        std::erase_if(channels_, [](const auto &entry) { return !entry.first.empty() && ares_queue_active_queries(entry.second.get()) == 0; });
        if (channels_.size() >= kMaxChannels) {
            error = "too many different DNS servers at once";
            return nullptr;
        }
    }
    ares_options options{};
    options.evsys = ARES_EVSYS_DEFAULT;
    options.qcache_max_ttl = 0;  // Dreamwork has its own cache
    ares_channeldata *opened = nullptr;
    int status = ares_init_options(&opened, &options, ARES_OPT_EVENT_THREAD | ARES_OPT_QUERY_CACHE);
    Channel result(opened);
    if (status == ARES_SUCCESS && !servers.empty()) status = ares_set_servers_csv(opened, servers.c_str());
    if (status != ARES_SUCCESS) {
        error = std::string(servers.empty() ? "DNS: " : "DNS servers: ") + ares_strerror(status);
        return nullptr;
    }
    return channels_.emplace(servers, std::move(result)).first->second.get();
}

void Resolver::query(const std::string &name, int type, const std::string &servers, bool public_only, Done done) {
    Reply failed;
    if (public_only && is_private_name(name)) failed.error = "names of private addresses can't be asked for";
    ares_channeldata *used = failed.error.empty() ? channel(servers, failed.error) : nullptr;
    if (used == nullptr) {
        done(std::move(failed));
        return;
    }
    const auto answered = [](void *argument, ares_status_t status, std::size_t, const ares_dns_record_t *message) {
        const std::unique_ptr<Question> question(static_cast<Question *>(argument));
        Reply reply;
        if (message == nullptr) {
            reply.error = ares_strerror(static_cast<int>(status));
        } else {
            reply = read(message, question->public_only);
        }
        question->done(std::move(reply));
    };
    ares_query_dnsrec(used, name.c_str(), ARES_CLASS_IN, static_cast<ares_dns_rec_type_t>(type), answered, new Question{std::move(done), public_only}, nullptr);
}

void Resolver::lookup(const std::string &host, int port, int family, bool public_only, Done done) {
    Reply failed;
    ares_channeldata *used = channel({}, failed.error);
    if (used == nullptr) {
        done(std::move(failed));
        return;
    }
    ares_addrinfo_hints hints{};
    hints.ai_family = family == 4 ? AF_INET : family == 6 ? AF_INET6 : AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    const auto answered = [](void *argument, int status, int, ares_addrinfo *list) {
        const std::unique_ptr<Question> question(static_cast<Question *>(argument));
        Reply reply;
        if (status != ARES_SUCCESS) reply.error = ares_strerror(status);
        for (const ares_addrinfo_node *node = list == nullptr ? nullptr : list->nodes; node != nullptr; node = node->ai_next) {
            sockaddr_storage address{};
            if (node->ai_family == AF_INET) {
                std::memcpy(&address, node->ai_addr, sizeof(sockaddr_in));
                reinterpret_cast<sockaddr_in *>(&address)->sin_port = htons(static_cast<std::uint16_t>(question->port));
            } else if (node->ai_family == AF_INET6) {
                std::memcpy(&address, node->ai_addr, sizeof(sockaddr_in6));
                reinterpret_cast<sockaddr_in6 *>(&address)->sin6_port = htons(static_cast<std::uint16_t>(question->port));
            } else {
                continue;
            }
            if (question->public_only && !is_public(reinterpret_cast<const sockaddr *>(&address))) continue;
            reply.addresses.push_back(address);
        }
        if (list != nullptr) ares_freeaddrinfo(list);
        if (reply.error.empty() && reply.addresses.empty()) reply.error = "the name has no address";
        question->done(std::move(reply));
    };
    ares_getaddrinfo(used, host.c_str(), nullptr, &hints, answered, new Question{std::move(done), public_only, port});
}

}  // namespace lucid::dns

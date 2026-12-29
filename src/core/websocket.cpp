#include "websocket.hpp"

#include "text.hpp"

#include <uv.h>
#include <zlib.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

namespace lucid::ws {
namespace {

constexpr std::size_t kMaxControl = 125;
constexpr std::size_t kMinCompressed = 64;  // smaller messages only get larger
constexpr std::uint8_t kFin = 0x80, kCompressed = 0x40, kReserved = 0x30, kMasked = 0x80;
constexpr std::string_view kTail("\x00\x00\xFF\xFF", 4);  // the end of a flush, not sent

std::array<std::uint8_t, 20> sha1(std::string data) {
    std::uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    const std::uint64_t bits = static_cast<std::uint64_t>(data.size()) * 8;
    data.push_back(static_cast<char>(0x80));
    while (data.size() % 64 != 56) data.push_back('\0');
    for (int shift = 56; shift >= 0; shift -= 8) data.push_back(static_cast<char>(bits >> shift));

    const auto rotate = [](std::uint32_t x, int n) { return x << n | x >> (32 - n); };
    for (std::size_t block = 0; block < data.size(); block += 64) {
        std::uint32_t w[80];
        for (std::size_t i = 0; i < 16; ++i) {
            w[i] = 0;
            for (std::size_t k = 0; k < 4; ++k) w[i] = w[i] << 8 | static_cast<std::uint8_t>(data[block + i * 4 + k]);
        }
        for (int i = 16; i < 80; ++i) w[i] = rotate(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; ++i) {
            const std::uint32_t f = i < 20   ? ((b & c) | (~b & d)) + 0x5A827999
                                    : i < 40 ? (b ^ c ^ d) + 0x6ED9EBA1
                                    : i < 60 ? ((b & c) | (b & d) | (c & d)) + 0x8F1BBCDC
                                             : (b ^ c ^ d) + 0xCA62C1D6;
            const std::uint32_t next = rotate(a, 5) + f + e + w[i];
            e = d;
            d = c;
            c = rotate(b, 30);
            b = a;
            a = next;
        }
        h[0] += a, h[1] += b, h[2] += c, h[3] += d, h[4] += e;
    }
    std::array<std::uint8_t, 20> digest;
    for (std::size_t i = 0; i < 20; ++i) digest[i] = static_cast<std::uint8_t>(h[i / 4] >> (24 - i % 4 * 8));
    return digest;
}

std::string base64(const std::uint8_t *data, std::size_t size) {
    static const char kDigits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (std::size_t i = 0; i < size; i += 3) {
        std::uint32_t group = data[i] << 16;
        if (i + 1 < size) group |= data[i + 1] << 8;
        if (i + 2 < size) group |= data[i + 2];
        out += kDigits[group >> 18];
        out += kDigits[group >> 12 & 63];
        out += i + 1 < size ? kDigits[group >> 6 & 63] : '=';
        out += i + 2 < size ? kDigits[group & 63] : '=';
    }
    return out;
}

std::string_view trim(std::string_view text) {
    const std::size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) return {};
    return text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}

std::vector<std::string_view> split(std::string_view text, char separator) {
    std::vector<std::string_view> parts;
    for (;;) {
        const std::size_t end = text.find(separator);
        if (const std::string_view part = trim(text.substr(0, end)); !part.empty()) parts.push_back(part);
        if (end == std::string_view::npos) return parts;
        text.remove_prefix(end + 1);
    }
}

// All values of a header, its lines count as one list.
std::vector<std::string_view> values_of(std::string_view headers, std::string_view name) {
    std::vector<std::string_view> values;
    for (const std::string_view line : split(headers, '\n')) {
        const std::size_t colon = line.find(':');
        if (colon == std::string_view::npos || !same_text(line.substr(0, colon), name)) continue;
        for (const std::string_view value : split(line.substr(colon + 1), ',')) values.push_back(value);
    }
    return values;
}

std::string read_extension(std::string_view value, Compression &compression) {
    const std::vector<std::string_view> parts = split(value, ';');
    if (parts.empty() || !same_text(parts[0], kOffer) || compression.enabled) return "the server uses an extension that was not offered";
    compression.enabled = true;
    for (std::size_t i = 1; i < parts.size(); ++i) {
        if (same_text(parts[i], "server_no_context_takeover")) compression.server_takeover = false;
        else if (same_text(parts[i], "client_no_context_takeover")) compression.client_takeover = false;
        // a smaller window needs nothing from us, one for the client was not offered
        else if (!same_text(trim(parts[i].substr(0, parts[i].find('='))), "server_max_window_bits")) return "unknown parameter of the compression";
    }
    return {};
}

}  // namespace

struct Deflater {
    z_stream stream{};
    bool open = false;
    ~Deflater() {
        if (open) deflateEnd(&stream);
    }
};

struct Inflater {
    z_stream stream{};
    bool open = false;
    ~Inflater() {
        if (open) inflateEnd(&stream);
    }
};

bool random_bytes(void *to, std::size_t size) { return uv_random(nullptr, nullptr, to, size, 0, nullptr) == 0; }

std::string make_key() {
    std::uint8_t bytes[16];
    return random_bytes(bytes, sizeof(bytes)) ? base64(bytes, sizeof(bytes)) : std::string();
}

std::string accept_of(std::string_view key) {
    const auto digest = sha1(std::string(key) + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11");
    return base64(digest.data(), digest.size());
}

std::string check_answer(std::string_view headers, std::string_view key, std::string_view protocols, bool offered, Compression &compression) {
    const auto has = [&](std::string_view name, std::string_view value) {
        const auto values = values_of(headers, name);
        return std::any_of(values.begin(), values.end(), [&](std::string_view entry) { return same_text(entry, value); });
    };
    if (!has("Upgrade", "websocket") || !has("Connection", "upgrade")) return "the server did not switch to WebSocket";
    const auto accept = values_of(headers, "Sec-WebSocket-Accept");
    if (accept.size() != 1 || accept[0] != accept_of(key)) return "wrong Sec-WebSocket-Accept";

    const auto extensions = values_of(headers, "Sec-WebSocket-Extensions");
    if (!extensions.empty() && !offered) return "the server uses an extension that was not offered";
    for (const std::string_view extension : extensions) {
        if (std::string error = read_extension(extension, compression); !error.empty()) return error;
    }

    const auto chosen = values_of(headers, "Sec-WebSocket-Protocol");
    const auto wanted = split(protocols, ',');
    if (chosen.size() > 1 || (chosen.size() == 1 && std::find(wanted.begin(), wanted.end(), chosen[0]) == wanted.end())) {
        return "the server uses a protocol that was not offered";
    }
    return {};
}

std::string choose_compression(std::string_view offers, Compression &compression) {
    for (const std::string_view offer : split(offers, ',')) {
        const std::vector<std::string_view> parts = split(offer, ';');
        if (parts.empty() || !same_text(parts[0], kOffer)) continue;
        Compression chosen;
        chosen.enabled = true;
        std::string answer = kOffer;
        bool possible = true;
        for (std::size_t i = 1; i < parts.size(); ++i) {
            const std::string_view name = trim(parts[i].substr(0, parts[i].find('=')));
            if (same_text(parts[i], "server_no_context_takeover")) {
                chosen.server_takeover = false;
                answer += "; server_no_context_takeover";
            } else if (same_text(parts[i], "client_no_context_takeover")) {
                chosen.client_takeover = false;
                answer += "; client_no_context_takeover";
            } else if (!same_text(name, "client_max_window_bits")) {
                possible = false;  // also server_max_window_bits: ours is always the full one
            }
        }
        if (!possible) continue;
        compression = chosen;
        return answer;
    }
    return {};
}

// --- Encoder

Encoder::Encoder(Side side) : side_(side) {}
Encoder::~Encoder() = default;

bool Encoder::compress(const Compression &compression) {
    takeover_ = side_ == Side::Client ? compression.client_takeover : compression.server_takeover;
    deflater_ = std::make_unique<Deflater>();
    deflater_->open = deflateInit2(&deflater_->stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) == Z_OK;
    return deflater_->open;
}

std::string Encoder::message(std::string_view data, bool binary) {
    const std::uint8_t first = kFin | static_cast<std::uint8_t>(binary ? Op::Binary : Op::Text);
    if (deflater_ == nullptr || data.size() < kMinCompressed) return frame(first, data);

    z_stream &stream = deflater_->stream;
    std::string out(data.size() / 2 + 64, '\0');
    std::size_t used = 0, position = 0;
    for (;;) {
        const std::size_t size = std::min<std::size_t>(data.size() - position, 1 << 30);
        const std::size_t room = std::min<std::size_t>(out.size() - used, 1 << 30);
        stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(data.data())) + position;
        stream.avail_in = static_cast<uInt>(size);
        stream.next_out = reinterpret_cast<Bytef *>(out.data()) + used;
        stream.avail_out = static_cast<uInt>(room);
        const bool last = position + size == data.size();
        const int status = deflate(&stream, last ? Z_SYNC_FLUSH : Z_NO_FLUSH);
        if (status != Z_OK && status != Z_BUF_ERROR) return {};
        position += size - stream.avail_in;
        used += room - stream.avail_out;
        // a flush is complete once there is room left
        if (last && stream.avail_in == 0 && stream.avail_out != 0) break;
        if (stream.avail_out == 0) out.resize(out.size() * 2);
    }
    if (!takeover_) deflateReset(&stream);
    std::string_view packed(out.data(), used);
    if (packed.size() >= kTail.size() && packed.substr(packed.size() - kTail.size()) == kTail) packed.remove_suffix(kTail.size());
    return frame(first | kCompressed, packed);
}

std::string Encoder::control(Op op, std::string_view payload) {
    return frame(kFin | static_cast<std::uint8_t>(op), payload.substr(0, kMaxControl));
}

std::string Encoder::frame(std::uint8_t first, std::string_view payload) {
    const bool masked = side_ == Side::Client;
    const std::uint8_t mask_bit = masked ? kMasked : 0;
    if (masked && random_used_ == random_.size()) {
        random_.resize(1024);
        random_used_ = 0;
        if (!random_bytes(random_.data(), random_.size())) {
            random_.clear();
            return {};
        }
    }

    std::string out;
    out.reserve(payload.size() + 14);
    out += static_cast<char>(first);
    const std::uint64_t size = payload.size();
    int bytes = 0;
    if (size < 126) {
        out += static_cast<char>(mask_bit | size);
    } else {
        bytes = size < 65536 ? 2 : 8;
        out += static_cast<char>(mask_bit | (bytes == 2 ? 126 : 127));
    }
    while (bytes-- > 0) out += static_cast<char>(size >> (bytes * 8));

    if (!masked) {
        out.append(payload);
        return out;
    }

    char mask[4];
    std::memcpy(mask, random_.data() + random_used_, 4);
    random_used_ += 4;
    out.append(mask, 4);
    const std::size_t start = out.size();
    out.append(payload);
    char *const to = out.data() + start;
    for (std::size_t i = 0; i < payload.size(); ++i) to[i] ^= mask[i & 3];
    return out;
}

// --- Decoder

Decoder::Decoder(Handler handler, std::uint64_t max_size, Side side) : handler_(std::move(handler)), max_size_(max_size), side_(side) {}
Decoder::~Decoder() = default;

bool Decoder::compress(const Compression &compression) {
    takeover_ = side_ == Side::Client ? compression.server_takeover : compression.client_takeover;
    inflater_ = std::make_unique<Inflater>();
    inflater_->open = inflateInit2(&inflater_->stream, -MAX_WBITS) == Z_OK;
    return inflater_->open;
}

bool Decoder::fail(int code, std::string error) {
    code_ = code;
    error_ = std::move(error);
    return false;
}

bool Decoder::feed(std::string_view data) {
    if (code_ != 0) return false;
    while (!closed_) {
        if (!in_payload_) {
            // 2 bytes, then the rest of the length and the mask
            const std::size_t extra = side_ == Side::Server ? 4 : 0;
            std::size_t wanted = 2;
            if (head_.size() >= 2) {
                const int length = head_[1] & 127;
                wanted += extra + (length == 126 ? 2 : length == 127 ? 8 : 0);
                // else a client without a mask would have to send 4 more bytes to hear of it
                if (extra != 0 && (head_[1] & kMasked) == 0) return fail(kProtocolError, "the client sent a frame without a mask");
            }
            const std::size_t size = std::min(wanted - head_.size(), data.size());
            head_.append(data.substr(0, size));
            data.remove_prefix(size);
            if (head_.size() < wanted) return true;
            if (wanted == 2 && (extra != 0 || (head_[1] & 127) >= 126)) continue;
            if (!begin_frame()) return false;
            head_.clear();
            in_payload_ = true;
        }

        std::string &to = op_ >= Op::Close ? control_ : message_;
        const auto size = static_cast<std::size_t>(std::min<std::uint64_t>(left_, data.size()));
        const std::size_t start = to.size();
        to.append(data.substr(0, size));
        if (side_ == Side::Server) {
            for (std::size_t i = start; i < to.size(); ++i) to[i] ^= mask_[mask_at_++ & 3];
        }
        data.remove_prefix(size);
        left_ -= size;
        if (left_ != 0) return true;
        in_payload_ = false;
        if (!end_frame()) return false;
        if (data.empty()) return true;
    }
    return true;
}

bool Decoder::begin_frame() {
    const auto first = static_cast<std::uint8_t>(head_[0]), second = static_cast<std::uint8_t>(head_[1]);
    if (side_ == Side::Server) {
        std::memcpy(mask_, head_.data() + head_.size() - 4, 4);
        mask_at_ = 0;
        head_.resize(head_.size() - 4);
    }
    left_ = second & 127;
    if (left_ >= 126) {
        left_ = 0;
        for (std::size_t i = 2; i < head_.size(); ++i) left_ = left_ << 8 | static_cast<std::uint8_t>(head_[i]);
        if (left_ < 126 || (head_.size() == 10 && left_ < 65536) || left_ >> 63 != 0) return fail(kProtocolError, "invalid length of a frame");
    }
    fin_ = (first & kFin) != 0;
    op_ = static_cast<Op>(first & 15);
    const bool compressed = (first & kCompressed) != 0;
    if ((first & kReserved) != 0) return fail(kProtocolError, "reserved bits of a frame are set");
    if (side_ == Side::Client && (second & kMasked) != 0) return fail(kProtocolError, "the server sent a masked frame");

    switch (op_) {
    case Op::Text:
    case Op::Binary:
        if (in_message_) return fail(kProtocolError, "a new message inside of another one");
        if (compressed && inflater_ == nullptr) return fail(kProtocolError, "a compressed frame without compression");
        in_message_ = true;
        binary_ = op_ == Op::Binary;
        compressed_ = compressed;
        break;
    case Op::Continuation:
        if (!in_message_) return fail(kProtocolError, "a continuation without a message");
        if (compressed) return fail(kProtocolError, "reserved bits of a frame are set");
        break;
    case Op::Close:
    case Op::Ping:
    case Op::Pong:
        if (!fin_ || left_ > kMaxControl || compressed) return fail(kProtocolError, "invalid control frame");
        control_.clear();
        return true;
    default:
        return fail(kProtocolError, "unknown type of a frame");
    }
    if (left_ > SIZE_MAX / 4 || too_large(message_.size() + left_)) return fail(kTooLarge, "the message is larger than " + std::to_string(max_size_) + " bytes");
    return true;
}

bool Decoder::end_frame() {
    if (op_ >= Op::Close) {
        if (op_ == Op::Close) {
            closed_ = true;
            if (!read_close(control_).valid) return fail(kProtocolError, "invalid close frame");
        }
        handler_.control(op_, control_);
        return true;
    }
    if (!fin_) return true;

    std::string message = std::move(message_);
    message_.clear();
    in_message_ = false;

    if (compressed_) {
        message.append(kTail);
        z_stream &stream = inflater_->stream;
        std::string out;
        std::size_t used = 0, position = 0;
        for (;;) {
            if (used == out.size()) {
                // one byte more than allowed tells if it is too large
                std::size_t size = std::max({out.size() * 2, message.size() * 2, std::size_t{256}});
                if (max_size_ != 0) size = static_cast<std::size_t>(std::min<std::uint64_t>(size, max_size_ + 1));
                out.resize(size);
            }
            const std::size_t size = std::min<std::size_t>(message.size() - position, 1 << 30);
            const std::size_t room = std::min<std::size_t>(out.size() - used, 1 << 30);
            stream.next_in = reinterpret_cast<Bytef *>(message.data()) + position;
            stream.avail_in = static_cast<uInt>(size);
            stream.next_out = reinterpret_cast<Bytef *>(out.data()) + used;
            stream.avail_out = static_cast<uInt>(room);
            const int status = inflate(&stream, Z_SYNC_FLUSH);
            position += size - stream.avail_in;
            used += room - stream.avail_out;
            if (too_large(used)) return fail(kTooLarge, "the message is larger than " + std::to_string(max_size_) + " bytes");
            // a sender may end the DEFLATE stream with a message, the next one starts a new stream
            if (status == Z_STREAM_END) inflateReset(&stream);
            else if (status != Z_OK && status != Z_BUF_ERROR) return fail(kInvalidData, "invalid compressed data");
            if (position == message.size() && stream.avail_out != 0) break;
            if (status == Z_BUF_ERROR && stream.avail_out != 0) return fail(kInvalidData, "invalid compressed data");
        }
        out.resize(used);
        if (!takeover_) inflateReset(&stream);
        message = std::move(out);
    }
    if (!binary_ && !is_utf8(message)) return fail(kInvalidData, "text that is not UTF-8");
    handler_.message(std::move(message), binary_);
    return true;
}

// --- Close frames

bool is_code(int code) { return (code >= 1000 && code <= 1014 && code != 1004 && code != 1005 && code != 1006) || (code >= 3000 && code <= 4999); }

CloseReason read_close(std::string_view payload) {
    CloseReason reason;
    if (payload.empty()) return reason;
    if (payload.size() == 1) {
        reason.valid = false;
        return reason;
    }
    reason.code = static_cast<std::uint8_t>(payload[0]) << 8 | static_cast<std::uint8_t>(payload[1]);
    reason.text = payload.substr(2);
    reason.valid = is_code(reason.code) && is_utf8(reason.text);
    return reason;
}

std::string write_close(int code, std::string_view text) {
    if (!is_code(code)) return {};
    std::size_t size = std::min(text.size(), kMaxControl - 2);
    while (size != 0 && size < text.size() && (text[size] & 0xC0) == 0x80) --size;
    std::string payload{static_cast<char>(code >> 8), static_cast<char>(code)};
    payload.append(text.substr(0, size));
    return payload;
}

}  // namespace lucid::ws

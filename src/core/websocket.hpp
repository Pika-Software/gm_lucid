#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

// The WebSocket protocol ( RFC 6455 ) with compression ( RFC 7692 ), only bytes: connections belong to Http.
namespace lucid::ws {

enum class Op : std::uint8_t { Continuation = 0, Text = 1, Binary = 2, Close = 8, Ping = 9, Pong = 10 };

// Codes of Close frames.
inline constexpr int kNormal = 1000, kProtocolError = 1002, kNoCode = 1005, kLost = 1006, kInvalidData = 1007, kTooLarge = 1009;

enum class Side : std::uint8_t { Client, Server };

// permessage-deflate as both sides agreed on it.
struct Compression {
    bool enabled = false;
    bool server_takeover = true;  // the server keeps its window from message to message
    bool client_takeover = true;
};

// What Compression is asked for with.
inline constexpr const char *kOffer = "permessage-deflate";

// `false` without random numbers.
bool random_bytes(void *to, std::size_t size);
std::string make_key();                         // Sec-WebSocket-Key, empty without random numbers
std::string accept_of(std::string_view key);    // Sec-WebSocket-Accept
// Checks the answer of a server: header lines, the key we sent, our Sec-WebSocket-Protocol. Returns the error or nothing.
std::string check_answer(std::string_view headers, std::string_view key, std::string_view protocols, bool offered, Compression &compression);

// For a server: takes the first offer of a client that works, returns our Sec-WebSocket-Extensions.
std::string choose_compression(std::string_view offers, Compression &compression);

struct Deflater;
struct Inflater;

// Makes the frames of one side, the ones of a client are masked.
class Encoder {
public:
    explicit Encoder(Side side = Side::Client);
    ~Encoder();
    // Before the first message.
    bool compress(const Compression &compression);
    // Empty if there is no memory for the compression or no random number.
    std::string message(std::string_view data, bool binary);
    // Up to 125 bytes.
    std::string control(Op op, std::string_view payload);

private:
    std::string frame(std::uint8_t first, std::string_view payload);

    Side side_;
    std::unique_ptr<Deflater> deflater_;
    bool takeover_ = true;
    std::string random_;
    std::size_t random_used_ = 0;
};

// Takes the frames of the other side in pieces of any size.
class Decoder {
public:
    struct Handler {
        std::function<void(std::string data, bool binary)> message;
        std::function<void(Op op, std::string_view payload)> control;
    };

    // `max_size` is the largest message after decoding, 0 is no limit.
    // `side` is ours.
    Decoder(Handler handler, std::uint64_t max_size, Side side = Side::Client);
    ~Decoder();
    bool compress(const Compression &compression);

    // `false` after an error, then nothing more is taken. Stops after a Close frame.
    bool feed(std::string_view data);
    int code() const { return code_; }  // for the Close frame
    const std::string &error() const { return error_; }

private:
    bool fail(int code, std::string error);
    bool begin_frame();
    bool end_frame();
    bool too_large(std::uint64_t size) const { return max_size_ != 0 && size > max_size_; }

    Handler handler_;
    std::uint64_t max_size_;
    Side side_;
    std::unique_ptr<Inflater> inflater_;
    bool takeover_ = true;

    std::string head_;       // of the current frame, until it is complete
    bool in_payload_ = false, fin_ = false;
    Op op_ = Op::Continuation;
    std::uint64_t left_ = 0;  // of the payload
    char mask_[4] = {};
    std::size_t mask_at_ = 0;
    std::string control_;

    bool in_message_ = false, binary_ = false, compressed_ = false;
    std::string message_;

    bool closed_ = false;
    int code_ = 0;
    std::string error_;
};

struct CloseReason {
    int code = kNoCode;
    std::string text;
    bool valid = true;
};
CloseReason read_close(std::string_view payload);
// The reason is cut to what fits, never inside of a character.
std::string write_close(int code, std::string_view text);
// Codes a side may send, 1005 and 1006 only exist locally.
bool is_code(int code);

}  // namespace lucid::ws

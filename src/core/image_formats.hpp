#pragma once

#include "image.hpp"

#include <optional>
#include <utility>

// Between image.cpp and the formats.
namespace lucid::image {

struct Context {
    const Job &job;
    std::string error{};

    bool fail(std::string message) {
        error = std::move(message);
        return false;
    }
    bool stopped() { return job.stop != nullptr && job.stop->load(std::memory_order_relaxed) && !fail("stopped"); }
    // Before anything is allocated for that many frames.
    bool check_size(std::uint64_t width, std::uint64_t height, std::uint64_t frames);
};

// RGBA8 frames in one piece, which is also the "frames" format: "TCFR", then little endian u32 width, height, count of
// the frames, loops, and for every frame u32 delay and its pixels.
class Image {
public:
    static constexpr std::string_view kMagic = "TCFR";

    std::uint32_t width = 0, height = 0, count = 0;
    std::uint32_t loops = 0;  // how often an animation plays, 0 is forever

    std::size_t pixels_size() const { return std::size_t{width} * height * 4; }
    // after Context::check_size, all pixels are transparent
    void create(std::uint32_t new_width, std::uint32_t new_height, std::uint32_t new_count);
    bool view(Context &context, std::string_view container);
    // only after create()
    std::uint8_t *write(std::uint32_t frame) { return reinterpret_cast<std::uint8_t *>(own_.data()) + offset(frame) + 4; }
    void set_delay(std::uint32_t frame, std::uint32_t ms);
    const std::uint8_t *pixels(std::uint32_t frame) const { return bytes() + offset(frame) + 4; }
    std::uint32_t delay(std::uint32_t frame) const;
    // Milliseconds, 0 for still images and VTF.
    std::optional<std::uint32_t> delay_override{};
    std::string take();

private:
    static constexpr std::size_t kHead = 20;
    std::size_t offset(std::uint32_t frame) const { return kHead + frame * (4 + pixels_size()); }
    const std::uint8_t *bytes() const { return reinterpret_cast<const std::uint8_t *>(own_.empty() ? view_.data() : own_.data()); }

    std::string own_{};
    std::string_view view_{};
};

struct VtfOptions {
    std::string pixel_format = "DXT5";
    bool mipmaps = true;
    std::uint32_t flags = 0;
};

std::uint32_t read_u32(const std::uint8_t *from);
void write_u32(std::uint8_t *to, std::uint32_t value);

// All return false after an error, which is in the context then.
bool decode_wuffs(Context &context, std::string_view data, Image &image);  // PNG, GIF, JPEG
bool decode_webp(Context &context, std::string_view data, Image &image);
bool decode_vtf(Context &context, std::string_view data, Image &image);
bool encode_png(Context &context, const Image &image, std::string &out);
bool encode_gif(Context &context, const Image &image, std::string &out);
bool encode_jpeg(Context &context, const Image &image, int quality, std::string &out);
bool encode_webp(Context &context, const Image &image, std::string &out);
bool encode_vtf(Context &context, const Image &image, const VtfOptions &options, std::string &out);
// Adds the bit of a TEXTUREFLAGS_ name, in any case and with or without that prefix.
bool add_vtf_flag(std::string_view name, std::uint32_t &flags);

// DXT1 and DXT5, `size` pixels of a side that is not a multiple of 4 repeat the last one. `out` has space for all blocks.
void compress_blocks(const std::uint8_t *rgba, std::size_t width, std::size_t height, bool dxt5, std::uint8_t *out);

}  // namespace lucid::image

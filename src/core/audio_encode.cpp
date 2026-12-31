#include "audio.hpp"

#include <FLAC/stream_encoder.h>
#include <ogg/ogg.h>
#include <opus.h>
#include <vorbis/vorbisenc.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <exception>
#include <memory>
#include <numeric>
#include <utility>

namespace lucid::audio {
namespace {

constexpr std::size_t kFrames = 4096;
constexpr double kPi = 3.14159265358979323846;

std::size_t size_of(Samples samples) {
    switch (samples) {
    case Samples::Uint8: return 1;
    case Samples::Int16: return 2;
    case Samples::Int24: return 3;
    default: return 4;
    }
}

// The samples as numbers, silence before and after them.
class Source {
public:
    explicit Source(const EncodeJob &job) : job_(job), size_(size_of(job.samples)), frames(job.data.size() / (size_ * job.channels)) {}

private:
    const EncodeJob &job_;
    const std::size_t size_;

public:
    const std::size_t frames;

    // from -1 to 1
    void read(std::int64_t first, std::size_t count, std::uint32_t channel, float *to) const {
        for (std::size_t i = 0; i < count; ++i) {
            const std::int64_t frame = first + static_cast<std::int64_t>(i);
            to[i] = frame < 0 || frame >= static_cast<std::int64_t>(frames) ? 0.0f : number(at(static_cast<std::size_t>(frame) * job_.channels + channel));
        }
    }

    // Integers with as many bits as FLAC gets.
    std::int32_t integer(std::size_t index) const {
        const char *from = at(index);
        if (job_.samples != Samples::Float32) return raw(from);
        return static_cast<std::int32_t>(std::lround(std::min(number(from) * 8388608.0, 8388607.0)));
    }

private:
    const char *at(std::size_t index) const { return job_.data.data() + index * size_; }

    std::int32_t raw(const char *from) const {
        std::uint32_t value = 0;
        std::memcpy(&value, from, size_);
        if (job_.samples == Samples::Uint8) return static_cast<std::int32_t>(value) - 128;
        const auto shift = static_cast<int>(32 - 8 * size_);
        return static_cast<std::int32_t>(value << shift) >> shift;
    }

    float number(const char *from) const {
        if (job_.samples == Samples::Float32) {
            float value;
            std::memcpy(&value, from, sizeof(value));
            // also for NaN
            return value >= -1 ? std::min(value, 1.0f) : value < -1 ? -1.0f : 0.0f;
        }
        return static_cast<float>(std::ldexp(static_cast<double>(raw(from)), 1 - static_cast<int>(8 * size_)));
    }
};

// Gives the samples at 48000 Hz: a windowed sinc, everything above half of the lower rate is gone.
class Resampler {
public:
    Resampler(const Source &source, std::uint32_t rate) : source_(source) {
        const std::uint32_t divisor = std::gcd(rate, kRate);
        up_ = kRate / divisor;
        down_ = rate / divisor;
        frames = static_cast<std::size_t>((static_cast<std::uint64_t>(source.frames) * up_ + down_ - 1) / down_);
        if (up_ == down_) return;

        const double scale = std::min(1.0, static_cast<double>(kRate) / rate);
        half_ = static_cast<std::size_t>(std::ceil(kCrossings / scale));
        // exact for all usual rates
        phases_ = std::min<std::uint64_t>(up_, 4096);
        filters_.resize(static_cast<std::size_t>(phases_) * 2 * half_);
        for (std::size_t phase = 0; phase < phases_; ++phase) {
            float *filter = &filters_[phase * 2 * half_];
            double sum = 0;
            for (std::size_t i = 0; i < 2 * half_; ++i) {
                const double x = (static_cast<double>(i) - static_cast<double>(half_ - 1) - static_cast<double>(phase) / static_cast<double>(phases_)) * scale;
                const double part = x / kCrossings;
                const double angle = kPi * x * kPassband;
                const double value = part * part >= 1 ? 0 : (x == 0 ? 1 : std::sin(angle) / angle) * bessel(kBeta * std::sqrt(1 - part * part));
                filter[i] = static_cast<float>(value);
                sum += value;
            }
            for (std::size_t i = 0; i < 2 * half_; ++i) filter[i] = static_cast<float>(filter[i] / sum);
        }
    }

    std::size_t frames = 0;

    void read(std::size_t first, std::size_t count, std::uint32_t channel, float *to) {
        if (up_ == down_) return source_.read(static_cast<std::int64_t>(first), count, channel, to);
        const auto [begin, unused] = place(first);
        const std::int64_t start = begin - static_cast<std::int64_t>(half_ - 1);
        input_.resize(static_cast<std::size_t>(place(first + count - 1).first - begin) + 2 * half_);
        source_.read(start, input_.size(), channel, input_.data());
        for (std::size_t i = 0; i < count; ++i) {
            const auto [frame, phase] = place(first + i);
            const float *filter = &filters_[phase * 2 * half_], *input = &input_[static_cast<std::size_t>(frame - begin)];
            float sum = 0;
            for (std::size_t k = 0; k < 2 * half_; ++k) sum += filter[k] * input[k];
            to[i] = sum;
        }
    }

private:
    static constexpr double kCrossings = 32, kPassband = 0.95, kBeta = 9;

    static double bessel(double x) {
        double sum = 1, term = 1;
        for (int i = 1; i < 40; ++i) {
            term *= x / (2 * i) * (x / (2 * i));
            sum += term;
        }
        return sum;
    }

    // The frame of the source before it and the filter for the rest.
    std::pair<std::int64_t, std::size_t> place(std::size_t index) const {
        const std::uint64_t at = static_cast<std::uint64_t>(index) * down_;
        const std::uint64_t phase = (at % up_ * phases_ + up_ / 2) / up_;
        return phase == phases_ ? std::pair{static_cast<std::int64_t>(at / up_) + 1, std::size_t{0}} : std::pair{static_cast<std::int64_t>(at / up_), static_cast<std::size_t>(phase)};
    }

    const Source &source_;
    std::uint64_t up_ = 1, down_ = 1, phases_ = 1;
    std::size_t half_ = 0;
    std::vector<float> filters_{}, input_{};
};

// What all encoders write to.
class Output {
public:
    explicit Output(const EncodeJob &job) : job_(job) {}

    std::string data{};
    std::string error{};

    bool fail(std::string message) {
        if (error.empty()) error = std::move(message);
        return false;
    }

    bool add(const void *bytes, std::size_t size) {
        if (size > job_.limit - std::min(job_.limit, data.size())) return fail("sound: too long");
        data.append(static_cast<const char *>(bytes), size);
        return true;
    }

    bool go_on() { return job_.stop == nullptr || !job_.stop->load(std::memory_order_relaxed) || fail("stopped"); }

private:
    const EncodeJob &job_;
};

class Ogg {
public:
    Ogg(const EncodeJob &job, Output &out) : out_(out) {
        // The number of the stream: another one for another sound, so files can be joined.
        std::uint32_t hash = 2166136261u;
        for (const char byte : job.data) hash = (hash ^ static_cast<unsigned char>(byte)) * 16777619u;
        if (ogg_stream_init(&stream_, static_cast<int>(hash)) != 0) out.fail("out of memory");
    }
    Ogg(const Ogg &) = delete;
    Ogg &operator=(const Ogg &) = delete;
    ~Ogg() { ogg_stream_clear(&stream_); }

    // `flush`: the next packet begins a new page.
    bool add(ogg_packet &packet, bool flush = false) {
        if (ogg_stream_packetin(&stream_, &packet) != 0) return out_.fail("out of memory");
        ogg_page page;
        while ((flush ? ogg_stream_flush(&stream_, &page) : ogg_stream_pageout(&stream_, &page)) != 0) {
            if (!out_.add(page.header, static_cast<std::size_t>(page.header_len)) || !out_.add(page.body, static_cast<std::size_t>(page.body_len))) return false;
        }
        return true;
    }

private:
    Output &out_;
    ogg_stream_state stream_{};
};

struct FlacDelete {
    void operator()(FLAC__StreamEncoder *encoder) const { FLAC__stream_encoder_delete(encoder); }
};

// The header is written again at the end, with the checksum.
struct FlacFile {
    Output &out;
    std::size_t at = 0;
};

FLAC__StreamEncoderWriteStatus flac_write(const FLAC__StreamEncoder *, const FLAC__byte bytes[], std::size_t size, std::uint32_t, std::uint32_t, void *data) {
    auto &file = *static_cast<FlacFile *>(data);
    const std::size_t inside = std::min(size, file.out.data.size() - file.at);
    std::memcpy(file.out.data.data() + file.at, bytes, inside);
    if (!file.out.add(bytes + inside, size - inside)) return FLAC__STREAM_ENCODER_WRITE_STATUS_FATAL_ERROR;
    file.at += size;
    return FLAC__STREAM_ENCODER_WRITE_STATUS_OK;
}

FLAC__StreamEncoderSeekStatus flac_seek(const FLAC__StreamEncoder *, FLAC__uint64 at, void *data) {
    auto &file = *static_cast<FlacFile *>(data);
    if (at > file.out.data.size()) return FLAC__STREAM_ENCODER_SEEK_STATUS_ERROR;
    file.at = static_cast<std::size_t>(at);
    return FLAC__STREAM_ENCODER_SEEK_STATUS_OK;
}

FLAC__StreamEncoderTellStatus flac_tell(const FLAC__StreamEncoder *, FLAC__uint64 *at, void *data) {
    *at = static_cast<FlacFile *>(data)->at;
    return FLAC__STREAM_ENCODER_TELL_STATUS_OK;
}

bool write_flac(const EncodeJob &job, const Source &source, Output &out) {
    // before the encoder, which can still write when it is deleted
    FlacFile file{out};
    const std::unique_ptr<FLAC__StreamEncoder, FlacDelete> encoder(FLAC__stream_encoder_new());
    if (encoder == nullptr) return out.fail("out of memory");
    const std::uint32_t bits = job.samples == Samples::Float32 ? 24 : static_cast<std::uint32_t>(8 * size_of(job.samples));
    FLAC__stream_encoder_set_channels(encoder.get(), job.channels);
    FLAC__stream_encoder_set_bits_per_sample(encoder.get(), bits);
    FLAC__stream_encoder_set_sample_rate(encoder.get(), job.rate);
    FLAC__stream_encoder_set_compression_level(encoder.get(), 5);
    // else unusual rates are not possible
    FLAC__stream_encoder_set_streamable_subset(encoder.get(), false);
    FLAC__stream_encoder_set_total_samples_estimate(encoder.get(), source.frames);
    if (FLAC__stream_encoder_init_stream(encoder.get(), flac_write, flac_seek, flac_tell, nullptr, &file) != FLAC__STREAM_ENCODER_INIT_STATUS_OK) {
        return out.fail("sound: FLAC can't store it");
    }
    std::vector<FLAC__int32> buffer(kFrames * job.channels);
    bool ok = true;
    for (std::size_t frame = 0; ok && frame < source.frames; frame += kFrames) {
        const std::size_t count = std::min(kFrames, source.frames - frame);
        for (std::size_t i = 0; i < count * job.channels; ++i) buffer[i] = source.integer(frame * job.channels + i);
        ok = out.go_on() && FLAC__stream_encoder_process_interleaved(encoder.get(), buffer.data(), static_cast<std::uint32_t>(count));
    }
    ok = FLAC__stream_encoder_finish(encoder.get()) && ok;
    return ok || out.fail("sound: FLAC can't store it");
}

struct Vorbis {
    vorbis_info info{};
    vorbis_comment comment{};
    vorbis_dsp_state state{};
    vorbis_block block{};
    bool started = false;

    Vorbis() {
        vorbis_info_init(&info);
        vorbis_comment_init(&comment);
    }
    Vorbis(const Vorbis &) = delete;
    Vorbis &operator=(const Vorbis &) = delete;
    ~Vorbis() {
        if (started) {
            vorbis_block_clear(&block);
            vorbis_dsp_clear(&state);
        }
        vorbis_comment_clear(&comment);
        vorbis_info_clear(&info);
    }
};

bool write_vorbis(const EncodeJob &job, const Source &source, Output &out) {
    Vorbis vorbis;
    if (vorbis_encode_init_vbr(&vorbis.info, static_cast<long>(job.channels), static_cast<long>(job.rate), job.quality / 10) != 0) {
        return out.fail("sound: Vorbis can't store a sample rate of " + std::to_string(job.rate));
    }
    if (vorbis_analysis_init(&vorbis.state, &vorbis.info) != 0) return out.fail("out of memory");
    vorbis.started = true;
    vorbis_block_init(&vorbis.state, &vorbis.block);

    Ogg ogg(job, out);
    ogg_packet head, comments, books;
    if (vorbis_analysis_headerout(&vorbis.state, &vorbis.comment, &head, &comments, &books) != 0) return out.fail("sound: Vorbis can't store it");
    if (!ogg.add(head, true) || !ogg.add(comments) || !ogg.add(books, true)) return false;

    for (std::size_t frame = 0;; frame += kFrames) {
        if (!out.go_on()) return false;
        const std::size_t count = std::min(kFrames, source.frames - std::min(source.frames, frame));
        if (count != 0) {
            float **buffer = vorbis_analysis_buffer(&vorbis.state, static_cast<int>(count));
            for (std::uint32_t channel = 0; channel < job.channels; ++channel) source.read(static_cast<std::int64_t>(frame), count, channel, buffer[channel]);
        }
        // nothing: that was the end
        vorbis_analysis_wrote(&vorbis.state, static_cast<int>(count));
        while (vorbis_analysis_blockout(&vorbis.state, &vorbis.block) == 1) {
            vorbis_analysis(&vorbis.block, nullptr);
            vorbis_bitrate_addblock(&vorbis.block);
            ogg_packet packet;
            while (vorbis_bitrate_flushpacket(&vorbis.state, &packet) != 0) {
                if (!ogg.add(packet, packet.e_o_s != 0)) return false;
            }
        }
        if (count == 0) return true;
    }
}

struct OpusDelete {
    void operator()(OpusEncoder *encoder) const { opus_encoder_destroy(encoder); }
};

void put(std::string &to, std::uint32_t value, int size) {
    for (int i = 0; i < size; ++i) to += static_cast<char>(value >> (8 * i));
}

ogg_packet packet_of(std::string &data, std::int64_t number) {
    ogg_packet packet{};
    packet.packet = reinterpret_cast<unsigned char *>(data.data());
    packet.bytes = static_cast<long>(data.size());
    packet.b_o_s = number == 0;
    packet.packetno = number;
    return packet;
}

// RFC 7845
bool write_opus(const EncodeJob &job, const Source &source, Output &out) {
    constexpr std::size_t kPart = 960;
    int status = OPUS_OK;
    const std::unique_ptr<OpusEncoder, OpusDelete> encoder(opus_encoder_create(static_cast<opus_int32>(kRate), static_cast<int>(job.channels), OPUS_APPLICATION_AUDIO, &status));
    if (encoder == nullptr) return out.fail("out of memory");
    // 32, 91 and 256 kbit/s for two channels
    const double bitrate = 32000 * std::exp2(job.quality * 0.3) * (job.channels == 1 ? 0.6 : 1.0);
    opus_encoder_ctl(encoder.get(), OPUS_SET_BITRATE(static_cast<opus_int32>(bitrate)));
    opus_int32 skip = 0;
    opus_encoder_ctl(encoder.get(), OPUS_GET_LOOKAHEAD(&skip));

    Ogg ogg(job, out);
    std::string head = "OpusHead\x01";
    head += static_cast<char>(job.channels);
    put(head, static_cast<std::uint32_t>(skip), 2);
    put(head, job.rate, 4);
    put(head, 0, 3);  // gain and the order of the channels
    std::string tags = "OpusTags";
    const std::string_view vendor = opus_get_version_string();
    put(tags, static_cast<std::uint32_t>(vendor.size()), 4);
    tags += vendor;
    put(tags, 0, 4);
    ogg_packet packet = packet_of(head, 0);
    if (!ogg.add(packet, true)) return false;
    packet = packet_of(tags, 1);
    if (!ogg.add(packet, true)) return false;

    Resampler resampler(source, job.rate);
    // the decoder begins with `skip` frames that are no part of the sound
    const std::size_t total = resampler.frames + static_cast<std::size_t>(skip);
    std::vector<float> channel(kPart), samples(kPart * job.channels);
    std::string buffer;
    std::int64_t number = 2;
    for (std::size_t at = 0; at < total; at += kPart, ++number) {
        if (!out.go_on()) return false;
        for (std::uint32_t c = 0; c < job.channels; ++c) {
            resampler.read(at, kPart, c, channel.data());
            for (std::size_t i = 0; i < kPart; ++i) samples[i * job.channels + c] = channel[i];
        }
        buffer.resize(1275 * 3);
        const int size = opus_encode_float(encoder.get(), samples.data(), static_cast<int>(kPart), reinterpret_cast<unsigned char *>(buffer.data()), static_cast<opus_int32>(buffer.size()));
        if (size < 0) return out.fail("sound: Opus can't store it");
        buffer.resize(static_cast<std::size_t>(size));
        packet = packet_of(buffer, number);
        packet.granulepos = static_cast<ogg_int64_t>(std::min(at + kPart, total));
        packet.e_o_s = at + kPart >= total;
        if (!ogg.add(packet, packet.e_o_s != 0)) return false;
    }
    return true;
}

bool run(const EncodeJob &job, Output &out) {
    if (job.rate < 1000 || job.rate > 768000) return out.fail("sound: sample rate " + std::to_string(job.rate) + " is not supported");
    if (job.channels == 0 || job.channels > (job.codec == Codec::Flac ? 8u : 2u)) return out.fail("sound: " + std::to_string(job.channels) + " channels are not supported");
    if (!(job.quality >= 0 && job.quality <= 10)) return out.fail("sound: the quality has to be from 0 to 10");
    if (job.data.size() % (size_of(job.samples) * job.channels) != 0) return out.fail("sound: no whole number of frames");
    if (job.data.empty()) return out.fail("sound: there is nothing in it");
    const Source source(job);
    switch (job.codec) {
    case Codec::Flac: return write_flac(job, source, out);
    case Codec::Vorbis: return write_vorbis(job, source, out);
    default: return write_opus(job, source, out);
    }
}

Encoded finish(const EncodeJob &job) {
    Output out(job);
    if (run(job, out) && out.error.empty()) return {std::move(out.data), {}};
    return {{}, std::move(out.error)};
}

}  // namespace

std::optional<Samples> find_samples(std::string_view name) {
    constexpr std::string_view names[] = {"uint8", "int16", "int24", "int32", "float32"};
    const auto *const found = std::find(std::begin(names), std::end(names), name);
    if (found == std::end(names)) return std::nullopt;
    return static_cast<Samples>(found - names);
}

std::optional<Codec> find_codec(std::string_view name) {
    constexpr std::string_view names[] = {"flac", "vorbis", "opus"};
    const auto *const found = std::find(std::begin(names), std::end(names), name);
    if (found == std::end(names)) return std::nullopt;
    return static_cast<Codec>(found - names);
}

Encoded encode(const EncodeJob &job) noexcept {
#ifdef __cpp_exceptions
    try {
        return finish(job);
    } catch (const std::exception &) {
        // of the buffers, the libraries are C
        return {{}, "out of memory"};
    }
#else
    return finish(job);
#endif
}

}  // namespace lucid::audio

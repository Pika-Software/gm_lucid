#include "audio.hpp"

#include <dr_flac.h>
#include <dr_mp3.h>
#include <dr_wav.h>
#include <opusfile.h>
#include <vorbis/vorbisfile.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <exception>
#include <utility>

namespace lucid::audio {
namespace {

constexpr std::size_t kFrames = 4096;
constexpr std::uint32_t kMaxChannels = 32;

struct Reader {
    std::string_view data;
    std::size_t at = 0;
};

// Collects what the decoders give.
class Collector {
public:
    Collector(const DecodeJob &job, Sound &sound) : job_(job), sound_(sound) {}

    std::string error{};

    bool begin(std::uint32_t rate, std::uint32_t channels) {
        if (rate < 1000 || rate > 768000) return fail("sound: sample rate " + std::to_string(rate) + " is not supported");
        if (channels == 0 || channels > kMaxChannels) return fail("sound: " + std::to_string(channels) + " channels are not supported");
        sound_.rate = rate;
        sound_.channels = std::min(channels, 2u);
        return true;
    }

    // More than two channels: the even ones are left, the odd ones right.
    bool add(const std::int16_t *samples, std::size_t frames, std::uint32_t channels) {
        if (job_.stop != nullptr && job_.stop->load(std::memory_order_relaxed)) return fail("stopped");
        std::vector<std::int16_t> &out = sound_.samples;
        const std::size_t count = frames * sound_.channels;
        if (count > (job_.limit - std::min(job_.limit, sound_.size())) / sizeof(std::int16_t)) return fail("sound: too long");
        if (channels == sound_.channels) {
            out.insert(out.end(), samples, samples + count);
            return true;
        }
        for (std::size_t i = 0; i < frames; ++i, samples += channels) {
            if (channels == 1) {
                out.push_back(samples[0]);
                out.push_back(samples[0]);
                continue;
            }
            int sums[2] = {}, counts[2] = {};
            for (std::uint32_t c = 0; c < channels; ++c) {
                sums[c & 1] += samples[c];
                ++counts[c & 1];
            }
            if (sound_.channels == 1) {
                out.push_back(static_cast<std::int16_t>((sums[0] + sums[1]) / (counts[0] + counts[1])));
            } else {
                out.push_back(static_cast<std::int16_t>(sums[0] / counts[0]));
                out.push_back(static_cast<std::int16_t>(sums[1] / counts[1]));
            }
        }
        return true;
    }

    bool fail(std::string message) {
        error = std::move(message);
        return false;
    }

private:
    const DecodeJob &job_;
    Sound &sound_;
};

void read_wav(std::string_view data, Collector &out) {
    drwav wav;
    if (!drwav_init_memory(&wav, data.data(), data.size(), nullptr)) {
        out.fail("sound: damaged WAV file or a codec in it that is not supported");
        return;
    }
    if (out.begin(wav.sampleRate, wav.channels)) {
        std::vector<std::int16_t> buffer(kFrames * wav.channels);
        while (const drwav_uint64 frames = drwav_read_pcm_frames_s16(&wav, kFrames, buffer.data())) {
            if (!out.add(buffer.data(), static_cast<std::size_t>(frames), wav.channels)) break;
        }
    }
    drwav_uninit(&wav);
}

void read_flac(std::string_view data, Collector &out) {
    drflac *flac = drflac_open_memory(data.data(), data.size(), nullptr);
    if (flac == nullptr) {
        out.fail("sound: damaged FLAC file");
        return;
    }
    if (out.begin(flac->sampleRate, flac->channels)) {
        std::vector<std::int16_t> buffer(kFrames * flac->channels);
        while (const drflac_uint64 frames = drflac_read_pcm_frames_s16(flac, kFrames, buffer.data())) {
            if (!out.add(buffer.data(), static_cast<std::size_t>(frames), flac->channels)) break;
        }
    }
    drflac_close(flac);
}

void read_mp3(std::string_view data, Collector &out) {
    drmp3 mp3;
    if (!drmp3_init_memory(&mp3, data.data(), data.size(), nullptr)) {
        out.fail("sound: damaged MP3 file");
        return;
    }
    if (out.begin(mp3.sampleRate, mp3.channels)) {
        std::vector<std::int16_t> buffer(kFrames * mp3.channels);
        while (const drmp3_uint64 frames = drmp3_read_pcm_frames_s16(&mp3, kFrames, buffer.data())) {
            if (!out.add(buffer.data(), static_cast<std::size_t>(frames), mp3.channels)) break;
        }
    }
    drmp3_uninit(&mp3);
}

std::size_t vorbis_read(void *to, std::size_t size, std::size_t count, void *source) {
    auto &reader = *static_cast<Reader *>(source);
    if (size == 0) return 0;
    count = std::min(count, (reader.data.size() - reader.at) / size);
    std::memcpy(to, reader.data.data() + reader.at, size * count);
    reader.at += size * count;
    return count;
}

int vorbis_seek(void *source, ogg_int64_t offset, int origin) {
    auto &reader = *static_cast<Reader *>(source);
    const auto size = static_cast<ogg_int64_t>(reader.data.size());
    const ogg_int64_t base = origin == SEEK_SET ? 0 : origin == SEEK_CUR ? static_cast<ogg_int64_t>(reader.at) : size;
    if (offset < -base || offset > size - base) return -1;
    reader.at = static_cast<std::size_t>(base + offset);
    return 0;
}

long vorbis_tell(void *source) { return static_cast<long>(static_cast<Reader *>(source)->at); }

void read_vorbis(std::string_view data, Collector &out) {
    // `long` of its interface has 32 bits on Windows
    if (data.size() > 0x7FFFFFFF) {
        out.fail("sound: too large");
        return;
    }
    Reader reader{data};
    OggVorbis_File file;
    if (ov_open_callbacks(&reader, &file, nullptr, 0, {vorbis_read, vorbis_seek, nullptr, vorbis_tell}) != 0) {
        out.fail("sound: damaged Ogg Vorbis file");
        return;
    }
    const vorbis_info *info = ov_info(&file, -1);
    if (info != nullptr && info->channels > 0 && info->rate > 0 && out.begin(static_cast<std::uint32_t>(info->rate), static_cast<std::uint32_t>(info->channels))) {
        const long rate = info->rate;
        std::vector<std::int16_t> buffer(kFrames * kMaxChannels);
        int errors = 0;
        while (true) {
            const long size = ov_read(&file, reinterpret_cast<char *>(buffer.data()), static_cast<int>(buffer.size() * 2), 0, 2, 1, nullptr);
            // a damaged part is skipped
            if (size < 0 && ++errors < 100) continue;
            if (size <= 0) break;
            info = ov_info(&file, -1);
            // another stream may follow, with its own format
            if (info == nullptr || info->rate != rate || info->channels < 1 || info->channels > static_cast<int>(kMaxChannels)) break;
            const auto channels = static_cast<std::uint32_t>(info->channels);
            if (!out.add(buffer.data(), static_cast<std::size_t>(size) / 2 / channels, channels)) break;
        }
    } else if (out.error.empty()) {
        out.fail("sound: damaged Ogg Vorbis file");
    }
    ov_clear(&file);
}

void read_opus(std::string_view data, Collector &out) {
    int status = 0;
    OggOpusFile *file = op_open_memory(reinterpret_cast<const unsigned char *>(data.data()), data.size(), &status);
    if (file == nullptr) {
        out.fail("sound: damaged Ogg Opus file");
        return;
    }
    const std::uint32_t channels = op_channel_count(file, 0) == 1 ? 1 : 2;
    if (out.begin(48000, channels)) {
        std::vector<std::int16_t> buffer(5760 * 2);
        int errors = 0;
        while (true) {
            const int frames = op_read_stereo(file, buffer.data(), static_cast<int>(buffer.size()));
            if (frames < 0 && ++errors < 100) continue;
            if (frames <= 0) break;
            if (!out.add(buffer.data(), static_cast<std::size_t>(frames), 2)) break;
        }
    }
    op_free(file);
}

bool has(std::string_view data, std::size_t at, std::string_view bytes) { return data.size() >= at + bytes.size() && data.compare(at, bytes.size(), bytes) == 0; }

void read(std::string_view data, Collector &out) {
    if (has(data, 0, "RIFF") || has(data, 0, "RIFX") || has(data, 0, "RF64") || has(data, 0, "riff") || has(data, 0, "FORM")) return read_wav(data, out);
    if (has(data, 0, "fLaC")) return read_flac(data, out);
    if (has(data, 0, "OggS")) {
        const std::string_view head = data.substr(0, 128);
        if (head.find("OpusHead") != std::string_view::npos) return read_opus(data, out);
        if (head.find("\x7F" "FLAC") != std::string_view::npos) return read_flac(data, out);
        return read_vorbis(data, out);
    }
    // MP3 has no signature: a tag or the start of a frame
    if (has(data, 0, "ID3") || (data.size() > 2 && data[0] == '\xFF' && (static_cast<unsigned char>(data[1]) & 0xE0) == 0xE0)) return read_mp3(data, out);
    out.fail("unknown sound format");
}

Decoded run(const DecodeJob &job) {
    auto sound = std::make_shared<Sound>();
    Collector out(job, *sound);
    read(job.data, out);
    if (out.error.empty() && sound->samples.empty()) out.fail("sound: there is nothing in it");
    if (!out.error.empty()) return {nullptr, std::move(out.error)};
    sound->samples.shrink_to_fit();
    return {std::move(sound), {}};
}

}  // namespace

Decoded decode(const DecodeJob &job) noexcept {
#ifdef __cpp_exceptions
    try {
        return run(job);
    } catch (const std::exception &) {
        // of the buffers, the libraries are C
        return {nullptr, "out of memory"};
    }
#else
    return run(job);
#endif
}

}  // namespace lucid::audio

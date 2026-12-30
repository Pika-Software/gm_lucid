// libFuzzer for the light compiler: any server can send such scenes to its players.
#include "../src/core/light.hpp"

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>

using namespace lucid::light;

// The first byte is how many bytes are places, the rest are changes, half of them with numbers that make sense.
extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *input, std::size_t size) {
    if (size < 2) return 0;
    const std::string_view data(reinterpret_cast<const char *>(input), size);
    const std::size_t places = std::min<std::size_t>(input[0] % 8 * sizeof(Sample), size - 2);
    std::string records(data.substr(2 + places)), light;
    if (input[1] % 2 == 1) {
        // a part with small numbers, a lamp of every kind and few rays
        std::string made;
        const auto put = [&](auto value) { made.append(reinterpret_cast<const char *>(&value), sizeof(value)); };
        const auto small = [&](std::size_t at) { return records.empty() ? 0.0f : static_cast<float>(static_cast<signed char>(records[at % records.size()])); };
        const std::uint32_t solids = static_cast<std::uint32_t>(records.size() / 9), skies = input[1] % 8;
        for (const std::uint32_t value : {1u, 1u, solids, skies}) put(value);
        for (std::size_t i = 0; i < solids * 9; ++i) put(small(i));
        for (std::size_t i = 0; i < solids * 3; ++i) put(0.5f);
        for (std::size_t i = 0; i < skies * 9; ++i) put(small(i * 5 + 1) * 4);
        put(2u);
        put(5u);
        for (std::uint32_t kind = 0; kind < 5; ++kind) {
            Lamp lamp;
            lamp.kind = static_cast<LampKind>(kind);
            lamp.origin = {small(kind), small(kind + 1), small(kind + 2)};
            lamp.normal = {0, 0, -1};
            lamp.color = {100, 100, 100};
            lamp.quadratic = 1;
            lamp.outer = kind == 3 ? 0.1f : 0.5f;
            lamp.inner = 0.7f;
            put(lamp);
        }
        put(3u);
        for (const float value : {0.0f, 0.0f, 50.0f, 16.0f, -10.0f, -10.0f, 40.0f, 10.0f, 10.0f, 60.0f}) put(value);
        put(4u);
        put(32u);
        put(3u);
        records = made + records;
        if (input[1] % 4 == 1) records = made;
    }
    Baker baker;
    // options of the input could ask for minutes of work
    const std::uint32_t rays = 4, few = 32;
    const bool is_changed = baker.change(records);
    std::string end;
    for (const std::uint32_t value : {rays, few, 2u}) end.append(reinterpret_cast<const char *>(&value), 4);
    if (!baker.change(end)) std::abort();
    // of one or four normals, the ones of the input can be anything
    std::string samples(data.substr(2, places));
    const std::uint32_t head[2] = {input[1] % 3 == 0 ? 32u : 0u, 1};
    if (input[1] % 2 == 1) {
        samples.resize(samples.size() - samples.size() % sizeof(Sample));
        for (std::size_t i = 0; i < samples.size(); i += 4) {
            const float value = i % 24 < 12 ? static_cast<float>(static_cast<signed char>(samples[i])) : i % 24 == 20 ? 1.0f : 0.0f;
            std::memcpy(&samples[i], &value, 4);
        }
        samples.insert(0, reinterpret_cast<const char *>(head), 8);
        if (is_changed && (!baker.bake(samples, light) || light.size() * 2 != samples.size() - 8)) std::abort();
    } else {
        baker.bake(samples, light);
    }
    for (std::size_t i = 0; i + 4 <= light.size(); i += 4) {
        float value = 0;
        std::memcpy(&value, &light[i], 4);
        if (!(value >= 0) && input[1] % 2 == 1) std::abort();
    }
    return 0;
}

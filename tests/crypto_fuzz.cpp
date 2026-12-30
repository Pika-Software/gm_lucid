// libFuzzer for the crypto jobs: any lengths and any keys, as every server can send them to its players.
// cmake --preset fuzz && cmake --build --preset fuzz && build/fuzz/crypto_fuzz -max_total_time=60 -max_len=4096
#include "../src/core/crypto.hpp"

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <string>
#include <string_view>

using namespace lucid;

namespace {

constexpr std::string_view kNames[] = {
    "argon2", "scrypt", "aes_gcm_encrypt", "aes_gcm_decrypt", "aes_cbc_encrypt", "aes_cbc_decrypt", "x25519_public", "x25519_shared", "ed25519_public",
    "ed25519_sign", "ed25519_verify", "rsa_pkcs1_sign", "rsa_pkcs1_verify", "rsa_pss_sign", "rsa_pss_verify", "rsa_oaep_encrypt", "rsa_oaep_decrypt", "rsa_keygen",
};

}  // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *input, std::size_t size) {
    constexpr std::size_t kHead = 2 + 2 * crypto::kMaxValues;
    if (size < kHead) return 0;
    crypto::Job job;
    job.operation = crypto::find_operation(kNames[input[0] % std::size(kNames)]);
    if (job.operation == nullptr) std::abort();
    for (std::size_t i = 0; i < job.operation->count; ++i) job.values[i] = static_cast<std::uint32_t>(input[2 + 2 * i] | (input[3 + 2 * i] & 15) << 8);
    job.memory = 1 << 20;
    job.time_ms = 200;
    if (job.operation->name == "rsa_keygen") job.values[1] = 512 + job.values[1] % 64;
    if (job.operation->name == "argon2") job.values[1] %= 4;

    // Fits the input to the lengths, else nothing gets behind the first check. The copy ends where the input ends: AddressSanitizer sees every read behind it.
    std::string data(reinterpret_cast<const char *>(input + kHead), size - kHead);
    const std::int64_t wanted = job.operation->size(job.values);
    if (wanted >= 0 && wanted < 65536 && input[1] % 16 != 0) {
        const std::size_t have = data.size();
        data.resize(static_cast<std::size_t>(wanted), '\x5a');
        for (std::size_t i = have; have != 0 && i < data.size(); ++i) data[i] = static_cast<char>(data[i - have] + 1);
    }
    char *exact = static_cast<char *>(std::malloc(data.size() + (data.empty() ? 1 : 0)));
    std::memcpy(exact, data.data(), data.size());
    job.input = {exact, data.size()};
    const crypto::Result result = crypto::process(job);
    std::free(exact);
    if (result.status != 0 && !result.output.empty()) std::abort();
    if (wanted != static_cast<std::int64_t>(data.size()) && result.status != crypto::kBadInput) std::abort();
    return 0;
}

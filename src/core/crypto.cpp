#include "crypto.hpp"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <new>
#include <utility>
#include <vector>

extern "C" {
#include "dw_common.h"

int argon2_job(const std::uint8_t *input, std::uint32_t type, std::uint32_t t_cost, std::uint32_t m_kib, std::uint32_t lanes, std::uint32_t out_len,
               std::uint32_t pwd_len, std::uint32_t salt_len, std::uint32_t secret_len, std::uint32_t ad_len);
int scrypt_job(const std::uint8_t *input, std::uint32_t pwd_len, std::uint32_t salt_len, std::uint32_t n, std::uint32_t r, std::uint32_t p, std::uint32_t out_len);
int aes_gcm_encrypt(const std::uint8_t *input, std::uint32_t key_len, std::uint32_t iv_len, std::uint32_t aad_len, std::uint32_t data_len);
int aes_gcm_decrypt(const std::uint8_t *input, std::uint32_t key_len, std::uint32_t iv_len, std::uint32_t aad_len, std::uint32_t data_len);
int aes_cbc_encrypt(const std::uint8_t *input, std::uint32_t key_len, std::uint32_t data_len);
int aes_cbc_decrypt(const std::uint8_t *input, std::uint32_t key_len, std::uint32_t data_len);
int x25519_public(const std::uint8_t *input);
int x25519_shared(const std::uint8_t *input);
int ed25519_public(const std::uint8_t *input);
int ed25519_sign(const std::uint8_t *input, std::uint32_t message_len);
int ed25519_verify(const std::uint8_t *input, std::uint32_t message_len);
int rsa_pkcs1_sign(const std::uint8_t *input, std::uint32_t n_bitlen, std::uint32_t plen, std::uint32_t qlen, std::uint32_t dplen, std::uint32_t dqlen,
                   std::uint32_t iqlen, std::uint32_t hash_id);
int rsa_pkcs1_verify(const std::uint8_t *input, std::uint32_t nlen, std::uint32_t elen, std::uint32_t sig_len, std::uint32_t hash_id);
int rsa_pss_sign(const std::uint8_t *input, std::uint32_t n_bitlen, std::uint32_t plen, std::uint32_t qlen, std::uint32_t dplen, std::uint32_t dqlen,
                 std::uint32_t iqlen, std::uint32_t hash_id, std::uint32_t salt_len, std::uint32_t seed_len);
int rsa_pss_verify(const std::uint8_t *input, std::uint32_t nlen, std::uint32_t elen, std::uint32_t sig_len, std::uint32_t hash_id, std::uint32_t salt_len);
int rsa_oaep_encrypt(const std::uint8_t *input, std::uint32_t nlen, std::uint32_t elen, std::uint32_t label_len, std::uint32_t message_len, std::uint32_t hash_id,
                     std::uint32_t seed_len);
int rsa_oaep_decrypt(const std::uint8_t *input, std::uint32_t n_bitlen, std::uint32_t plen, std::uint32_t qlen, std::uint32_t dplen, std::uint32_t dqlen,
                     std::uint32_t iqlen, std::uint32_t hash_id, std::uint32_t label_len, std::uint32_t ciphertext_len);
int rsa_keygen(const std::uint8_t *input, std::uint32_t seed_len, std::uint32_t bits, std::uint32_t pubexp);
}

namespace lucid::crypto {

namespace {

using Clock = std::chrono::steady_clock;

// Of the job that this thread runs, the C code asks for it with the functions of dw_common.h.
struct Context {
    const std::atomic<bool> *stop = nullptr;
    Clock::time_point deadline = Clock::time_point::max();
    std::string output{};
    std::vector<std::pair<void *, std::size_t>> blocks{};

    Context() = default;
    Context(const Context &) = delete;
    Context &operator=(const Context &) = delete;
    ~Context() {
        for (const auto &[block, size] : blocks) {
            wipe(block, size);
            std::free(block);
        }
    }
};
thread_local Context *current = nullptr;

constexpr std::int64_t kInvalid = -1;
constexpr std::uint32_t kMaxKey = 512;  // bytes of one number of an RSA key, 4096 bits

std::int64_t digest_size(std::uint32_t hash) { return hash == 0 ? 32 : hash == 1 ? 48 : hash == 2 ? 64 : kInvalid; }

template <typename... Sizes>
std::int64_t sum(Sizes... sizes) {
    return (std::int64_t{sizes} + ...);
}

// n_bitlen, plen, qlen, dplen, dqlen, iqlen
std::int64_t private_size(const Values &v) {
    if (v[0] < 512 || v[0] > kMaxKey * 8) return kInvalid;
    std::int64_t size = 0;
    for (std::size_t i = 1; i <= 5; ++i) {
        // BearSSL trusts that a key is complete
        if (v[i] == 0 || v[i] > kMaxKey) return kInvalid;
        size += v[i];
    }
    return size;
}

// nlen, elen
std::int64_t public_size(const Values &v) {
    if (v[0] == 0 || v[0] > kMaxKey || v[1] == 0 || v[1] > kMaxKey) return kInvalid;
    return sum(v[0], v[1]);
}

// all of them, or invalid
std::int64_t join(std::int64_t first, std::int64_t second, std::int64_t rest = 0) { return first < 0 || second < 0 ? kInvalid : first + second + rest; }

double little(const Values &) { return 0; }

constexpr Operation kOperations[] = {
    {"argon2", 9, true, [](const Values &v) { return sum(v[5], v[6], v[7], v[8]); },
     [](const std::uint8_t *in, const Values &v) { return argon2_job(in, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8]); },
     [](const Values &v) { return 1024.0 * v[2] + v[4]; }},
    {"scrypt", 6, true, [](const Values &v) { return sum(v[0], v[1]); },
     [](const std::uint8_t *in, const Values &v) { return scrypt_job(in, v[0], v[1], v[2], v[3], v[4], v[5]); },
     [](const Values &v) { return 128.0 * v[3] * (1.0 + v[2] + v[4]) + v[5]; }},
    {"aes_gcm_encrypt", 4, false, [](const Values &v) { return sum(v[0], v[1], v[2], v[3]); },
     [](const std::uint8_t *in, const Values &v) { return aes_gcm_encrypt(in, v[0], v[1], v[2], v[3]); }, little},
    {"aes_gcm_decrypt", 4, false, [](const Values &v) { return sum(v[0], v[1], v[2], v[3], 16); },
     [](const std::uint8_t *in, const Values &v) { return aes_gcm_decrypt(in, v[0], v[1], v[2], v[3]); }, little},
    {"aes_cbc_encrypt", 2, false, [](const Values &v) { return sum(v[0], 16, v[1]); },
     [](const std::uint8_t *in, const Values &v) { return aes_cbc_encrypt(in, v[0], v[1]); }, little},
    {"aes_cbc_decrypt", 2, false, [](const Values &v) { return sum(v[0], 16, v[1]); },
     [](const std::uint8_t *in, const Values &v) { return aes_cbc_decrypt(in, v[0], v[1]); }, little},
    {"x25519_public", 0, false, [](const Values &) { return std::int64_t{32}; },
     [](const std::uint8_t *in, const Values &) { return x25519_public(in); }, little},
    {"x25519_shared", 0, false, [](const Values &) { return std::int64_t{64}; },
     [](const std::uint8_t *in, const Values &) { return x25519_shared(in); }, little},
    {"ed25519_public", 0, false, [](const Values &) { return std::int64_t{32}; },
     [](const std::uint8_t *in, const Values &) { return ed25519_public(in); }, little},
    {"ed25519_sign", 1, false, [](const Values &v) { return sum(32, v[0]); },
     [](const std::uint8_t *in, const Values &v) { return ed25519_sign(in, v[0]); }, little},
    {"ed25519_verify", 1, false, [](const Values &v) { return sum(96, v[0]); },
     [](const std::uint8_t *in, const Values &v) { return ed25519_verify(in, v[0]); }, little},
    {"rsa_pkcs1_sign", 7, false, [](const Values &v) { return join(private_size(v), digest_size(v[6])); },
     [](const std::uint8_t *in, const Values &v) { return rsa_pkcs1_sign(in, v[0], v[1], v[2], v[3], v[4], v[5], v[6]); }, little},
    {"rsa_pkcs1_verify", 4, false, [](const Values &v) { return join(public_size(v), digest_size(v[3]), v[2]); },
     [](const std::uint8_t *in, const Values &v) { return rsa_pkcs1_verify(in, v[0], v[1], v[2], v[3]); }, little},
    {"rsa_pss_sign", 9, false, [](const Values &v) { return join(private_size(v), digest_size(v[6]), v[8]); },
     [](const std::uint8_t *in, const Values &v) { return rsa_pss_sign(in, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8]); }, little},
    {"rsa_pss_verify", 5, false, [](const Values &v) { return join(public_size(v), digest_size(v[3]), v[2]); },
     [](const std::uint8_t *in, const Values &v) { return rsa_pss_verify(in, v[0], v[1], v[2], v[3], v[4]); }, little},
    {"rsa_oaep_encrypt", 6, false, [](const Values &v) { return join(public_size(v), sum(v[2], v[3], v[5])); },
     [](const std::uint8_t *in, const Values &v) { return rsa_oaep_encrypt(in, v[0], v[1], v[2], v[3], v[4], v[5]); }, little},
    {"rsa_oaep_decrypt", 9, false, [](const Values &v) { return join(private_size(v), sum(v[7], v[8])); },
     [](const std::uint8_t *in, const Values &v) { return rsa_oaep_decrypt(in, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8]); }, little},
    {"rsa_keygen", 3, true, [](const Values &v) { return sum(v[0]); },
     [](const std::uint8_t *in, const Values &v) { return rsa_keygen(in, v[0], v[1], v[2]); }, little},
};

}  // namespace

const Operation *find_operation(std::string_view name) {
    for (const Operation &operation : kOperations) {
        if (operation.name == name) return &operation;
    }
    return nullptr;
}

void wipe(void *data, std::size_t size) noexcept {
    static void *(*const volatile set)(void *, int, std::size_t) = std::memset;
    if (size != 0) set(data, 0, size);
}

Result process(const Job &job) noexcept {
    Result result;
    const std::int64_t size = job.operation->size(job.values);
    // the C code trusts the lengths
    if (size < 0 || static_cast<std::uint64_t>(size) != job.input.size()) {
        result.status = kBadInput;
        return result;
    }
    if (job.operation->memory(job.values) > static_cast<double>(job.memory)) {
        result.status = kOutOfMemory;
        return result;
    }
    Context context;
    context.stop = job.stop;
    if (job.time_ms != 0) context.deadline = Clock::now() + std::chrono::milliseconds(job.time_ms);
    current = &context;
    // an empty view can be a null pointer, which the C code would do arithmetic with
    const char *input = job.input.empty() ? "" : job.input.data();
    result.status = job.operation->call(reinterpret_cast<const std::uint8_t *>(input), job.values);
    current = nullptr;
    if (result.status == kOk) result.output = std::move(context.output);
    else wipe(context.output.data(), context.output.size());
    return result;
}

}  // namespace lucid::crypto

using lucid::crypto::current;

extern "C" void *dw_alloc(std::size_t size) {
    try {
        current->blocks.reserve(current->blocks.size() + 1);
    } catch (...) {
        return nullptr;
    }
    void *block = std::malloc(size == 0 ? 1 : size);
    if (block != nullptr) current->blocks.emplace_back(block, size);
    return block;
}

extern "C" int dw_stopped() {
    if (current->stop != nullptr && current->stop->load(std::memory_order_relaxed)) return 1;
    return current->deadline != lucid::crypto::Clock::time_point::max() && lucid::crypto::Clock::now() >= current->deadline;
}

extern "C" std::uint8_t *dw_output(std::uint32_t size) {
    try {
        current->output.assign(size, '\0');
    } catch (...) {
        return nullptr;
    }
    return reinterpret_cast<std::uint8_t *>(current->output.data());
}

extern "C" void dw_output_shrink(std::uint32_t size) {
    std::string &output = current->output;
    if (size >= output.size()) return;
    lucid::crypto::wipe(output.data() + size, output.size() - size);
    output.resize(size);
}

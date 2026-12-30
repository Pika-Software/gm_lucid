// Tests of the crypto jobs without Lua. Usage: crypto_test [name], crypto_test --bench, or for tests/crypto_native.cjs: crypto_test --serve
#include "../src/core/crypto.hpp"
#include "../src/core/runtime.hpp"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#endif

using namespace lucid;
using namespace std::string_literals;
using Clock = std::chrono::steady_clock;
using crypto::Values;

namespace {

int failures = 0;

#define CHECK(condition)                                                  \
    do {                                                                  \
        if (!(condition)) {                                               \
            std::printf("  %s:%d: %s\n", __FILE__, __LINE__, #condition); \
            ++failures;                                                   \
        }                                                                 \
    } while (0)

std::string hex(std::string_view data) {
    std::string out;
    for (const char c : data) {
        char part[3];
        std::snprintf(part, sizeof part, "%02x", static_cast<unsigned char>(c));
        out += part;
    }
    return out;
}

std::string bytes(std::string_view text) {
    std::string out;
    for (std::size_t i = 0; i + 1 < text.size(); i += 2) out += static_cast<char>(std::stoi(std::string(text.substr(i, 2)), nullptr, 16));
    return out;
}

crypto::Job job(std::string_view name, std::string_view input, Values values = {}) {
    crypto::Job job;
    job.operation = crypto::find_operation(name);
    job.input = input;
    job.values = values;
    return job;
}

crypto::Result run(std::string_view name, const std::string &input, Values values = {}) { return crypto::process(job(name, input, values)); }

std::uint32_t count(std::string_view text) { return static_cast<std::uint32_t>(text.size()); }

struct Key {
    std::string secret, open;                     // p | q | dp | dq | qi, n | e
    std::uint32_t parts[7]{};                     // p q dp dq qi n e
    Values sign(std::initializer_list<std::uint32_t> rest) const {
        Values v{parts[5] * 8, parts[0], parts[1], parts[2], parts[3], parts[4]};
        std::size_t i = 6;
        for (const auto value : rest) v[i++] = value;
        return v;
    }
    Values verify(std::initializer_list<std::uint32_t> rest) const {
        Values v{parts[5], parts[6]};
        std::size_t i = 2;
        for (const auto value : rest) v[i++] = value;
        return v;
    }
};

Key make_key(std::uint32_t bits) {
    Key key;
    const crypto::Result result = run("rsa_keygen", std::string(48, 'e'), {48, bits, 65537});
    CHECK(result.status == 0 && result.output.size() > 28);
    if (result.output.size() <= 28) return key;
    std::size_t total = 28, secret = 0;
    for (int i = 0; i < 7; ++i) {
        for (int k = 0; k < 4; ++k) key.parts[i] = key.parts[i] << 8 | static_cast<unsigned char>(result.output[static_cast<std::size_t>(i * 4 + k)]);
        total += key.parts[i];
        if (i < 5) secret += key.parts[i];
    }
    CHECK(total == result.output.size());
    key.secret = result.output.substr(28, secret);
    key.open = result.output.substr(28 + secret);
    return key;
}

// RFC 9106, 7914, 7748 and 8032, NIST for AES. The large collections are in modules/crypto/test, see tests/crypto.sh.
void vectors() {
    const std::string argon = std::string(32, 1) + std::string(16, 2) + std::string(8, 3) + std::string(12, 4);
    const char *tags[] = {"512b391b6f1162975371d30919734294f868e3be3984f3c1a13a4db9fabe4acb", "c814d9d1dc7f37aa13f0d77f2494bda1c8de6b016dd388d29952a4c4672b6ce8",
                          "0d640df58d78766c08c037a34a8b53c9d01ef0452d75b65eb52520e96b01e659"};
    for (std::uint32_t type = 0; type < 3; ++type) CHECK(hex(run("argon2", argon, {type, 3, 32, 4, 32, 32, 16, 8, 12}).output) == tags[type]);
    CHECK(argon == std::string(32, 1) + std::string(16, 2) + std::string(8, 3) + std::string(12, 4));

    CHECK(hex(run("scrypt", "", {0, 0, 16, 1, 1, 64}).output) ==
          "77d6576238657b203b19ca42c18a0497f16b4844e3074ae8dfdffa3fede21442fcd0069ded0948f8326a753a0fc81f17e8d3e0fb2e0d3628cf35e20c38d18906");
    CHECK(hex(run("scrypt", "passwordNaCl", {8, 4, 1024, 8, 16, 64}).output) ==
          "fdbabe1c9d3472007856e7190d01e9fe7c6ad7cbc8237830e77376634b3731622eaf30d92e22a3886ff109279d9830dac727afb94a83ee6d8360cbdfa2cc0640");

    const std::string alice = bytes("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a");
    const std::string bob = bytes("de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f");
    CHECK(hex(run("x25519_public", alice).output) == "8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a");
    CHECK(hex(run("x25519_shared", alice + bob).output) == "4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742");
    CHECK(run("x25519_shared", alice + std::string(32, '\0')).status == crypto::kFailed);

    const std::string seed = bytes("4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb");
    const std::string open = run("ed25519_public", seed).output;
    CHECK(hex(open) == "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c");
    std::string signature = run("ed25519_sign", seed + "\x72", {1}).output;
    CHECK(hex(signature) == "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00");
    CHECK(run("ed25519_verify", open + signature + "\x72", {1}).status == 0);
    signature[3] ^= 1;
    CHECK(run("ed25519_verify", open + signature + "\x72", {1}).status == crypto::kFailed);

    // GCM test case 1 and 2 of its specification
    CHECK(hex(run("aes_gcm_encrypt", std::string(28, '\0'), {16, 12, 0, 0}).output) == "58e2fccefa7e3061367f1d57a4e7455a");
    CHECK(hex(run("aes_gcm_encrypt", std::string(44, '\0'), {16, 12, 0, 16}).output) == "0388dace60b6a392f328c2b971b2fe78ab6e47d42cec13bdf53a67b21257bddf");
    // SP 800-38A F.2.1, the block of padding is behind it
    const std::string cbc = run("aes_cbc_encrypt", bytes("2b7e151628aed2a6abf7158809cf4f3c000102030405060708090a0b0c0d0e0f6bc1bee22e409f96e93d7e117393172a"), {16, 16}).output;
    CHECK(cbc.size() == 32 && hex(cbc.substr(0, 16)) == "7649abac8119b246cee98e9b12e9197d");
}

void aes() {
    for (const std::uint32_t key : {16u, 24u, 32u}) {
        for (const std::size_t length : {0u, 1u, 15u, 16u, 17u, 100u, 4096u, 70001u}) {
            const std::string head(key, 'k');
            std::string data(length, '\0');
            for (std::size_t i = 0; i < length; ++i) data[i] = static_cast<char>(i * 7 + i / 256);
            std::string sealed = run("aes_gcm_encrypt", head + "initialvectoraad" + data, {key, 13, 3, count(data)}).output;
            CHECK(sealed.size() == length + 16);
            CHECK(run("aes_gcm_decrypt", head + "initialvectoraad" + sealed, {key, 13, 3, count(data)}).output == data);
            sealed[length / 2] ^= 1;
            const crypto::Result wrong = run("aes_gcm_decrypt", head + "initialvectoraad" + sealed, {key, 13, 3, count(data)});
            CHECK(wrong.status == crypto::kFailed && wrong.output.empty());
            const std::string blocks = run("aes_cbc_encrypt", head + std::string(16, 'i') + data, {key, count(data)}).output;
            CHECK(blocks.size() == (length / 16 + 1) * 16);
            const crypto::Result back = run("aes_cbc_decrypt", head + std::string(16, 'i') + blocks, {key, count(blocks)});
            CHECK(back.status == 0 && back.output == data);
        }
    }
    CHECK(run("aes_gcm_encrypt", std::string(27, 'k'), {15, 12, 0, 0}).status == -2);
    CHECK(run("aes_cbc_decrypt", std::string(47, 'k'), {16, 15}).status == crypto::kBadInput);
}

void rsa() {
    const Key key = make_key(1024);
    for (std::uint32_t hash = 0; hash < 3; ++hash) {
        const std::string digest(32 + 16 * hash, 'd'), seed(32, 's');
        std::string signature = run("rsa_pkcs1_sign", key.secret + digest, key.sign({hash})).output;
        CHECK(signature.size() == 128);
        CHECK(run("rsa_pkcs1_verify", key.open + signature + digest, key.verify({128, hash})).status == 0);
        signature[5] ^= 1;
        CHECK(run("rsa_pkcs1_verify", key.open + signature + digest, key.verify({128, hash})).status == crypto::kFailed);
        const std::string pss = run("rsa_pss_sign", key.secret + digest + seed, key.sign({hash, 20, 32})).output;
        CHECK(run("rsa_pss_verify", key.open + pss + digest, key.verify({128, hash, 20})).status == 0);
        CHECK(run("rsa_pss_verify", key.open + pss + digest, key.verify({128, hash, 21})).status == crypto::kFailed);
        CHECK(run("rsa_pss_sign", key.secret + digest + seed, key.sign({hash, 4000000000u, 32})).status == crypto::kFailed);
    }
    const std::string sealed = run("rsa_oaep_encrypt", key.open + "label" + "message" + std::string(32, 's'), key.verify({5, 7, 0, 32})).output;
    CHECK(run("rsa_oaep_decrypt", key.secret + "label" + sealed, key.sign({0, 5, 128})).output == "message");
    CHECK(run("rsa_oaep_decrypt", key.secret + "labex" + sealed, key.sign({0, 5, 128})).status == crypto::kFailed);
}

// Every length that is not the one of the input has to be refused before the C code reads anything.
void lengths() {
    const std::string input(200, 'x');
    const std::uint32_t values[] = {0, 1, 16, 201, 65536, 0x7fffffff, 0x80000000u, 0xffffffffu};
    for (const char *name : {"argon2", "scrypt", "aes_gcm_encrypt", "aes_gcm_decrypt", "aes_cbc_encrypt", "aes_cbc_decrypt", "x25519_public", "x25519_shared", "ed25519_public",
                             "ed25519_sign", "ed25519_verify", "rsa_pkcs1_sign", "rsa_pkcs1_verify", "rsa_pss_sign", "rsa_pss_verify", "rsa_oaep_encrypt", "rsa_oaep_decrypt",
                             "rsa_keygen"}) {
        CHECK(crypto::find_operation(name) != nullptr);
        for (const std::uint32_t value : values) {
            Values all;
            all.fill(value);
            CHECK(run(name, input, all).status == crypto::kBadInput);
        }
    }
    CHECK(crypto::find_operation("") == nullptr && crypto::find_operation("argon") == nullptr);
    // sums that would be right with 32 bits
    CHECK(run("aes_gcm_encrypt", input, {16, 12, 0xffffffffu, 173}).status == crypto::kBadInput);
    CHECK(run("aes_cbc_decrypt", input, {32, 0xffffffffu}).status == crypto::kBadInput);
}

void limits() {
    crypto::Job large = job("argon2", "passwordsaltsalt", {2, 1, 65536, 1, 32, 8, 8, 0, 0});
    large.memory = 1 << 20;
    CHECK(crypto::process(large).status == crypto::kOutOfMemory);
    large = job("scrypt", "ab", {1, 1, 65536, 8, 1, 32});
    large.memory = 1 << 20;
    CHECK(crypto::process(large).status == crypto::kOutOfMemory);
    CHECK(run("scrypt", "ab", {1, 1, 0x80000000u, 0xffffffffu, 0xffffffffu, 32}).status == crypto::kOutOfMemory);
    CHECK(run("argon2", "passwordsaltsalt", {2, 1, 0xffffffffu, 1, 32, 8, 8, 0, 0}).status == crypto::kOutOfMemory);
    CHECK(run("scrypt", "ab", {1, 1, 1000, 8, 1, 32}).status == crypto::kBadInput);

    // would take minutes
    const crypto::Job slow[] = {job("argon2", "passwordsaltsalt", {2, 100000, 8192, 1, 32, 8, 8, 0, 0}), job("scrypt", "ab", {1, 1, 16384, 8, 4000, 32}),
                                job("scrypt", "ab", {1, 1, 2, 1, 4000000, 1000000000}), job("scrypt", "ab", {1, 1, 2, 4000000, 1, 32})};
    for (crypto::Job one : slow) {
        one.time_ms = 100;
        auto start = Clock::now();
        CHECK(crypto::process(one).status == crypto::kStopped);
        CHECK(Clock::now() - start < std::chrono::seconds(20));
        std::atomic<bool> stop{false};
        one.time_ms = 0;
        one.stop = &stop;
        std::thread other([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            stop = true;
        });
        CHECK(crypto::process(one).status == crypto::kStopped);
        other.join();
    }
}

std::map<Id, Event> collect(Runtime &runtime, std::size_t count) {
    std::map<Id, Event> events;
    const auto limit = Clock::now() + std::chrono::seconds(100);
    while (events.size() < count && Clock::now() < limit) {
        if (auto event = runtime.poll()) events.emplace(event->id, std::move(*event));
        else std::this_thread::yield();
    }
    CHECK(events.size() == count);
    return events;
}

void threads() {
    Runtime runtime;
    std::map<Id, std::pair<int, std::string>> expected;
    for (std::uint32_t i = 0; i < 60; ++i) {
        const std::string input = "password" + std::string(8, static_cast<char>('a' + i % 26));
        const std::string twice = input + input;
        for (const crypto::Job &one : {job("argon2", input, {i % 3, 1, 256 + i, 1 + i % 4, 32, 8, 8, 0, 0}), job("scrypt", input, {8, 8, 64, 2, 1 + i % 3, 40}),
                                       job("ed25519_sign", twice, {0}), job("aes_gcm_encrypt", twice, {16, 8, 4, 4}), job("aes_gcm_encrypt", input, {15, 1, 0, 0})}) {
            const crypto::Result result = crypto::process(one);
            expected.emplace(runtime.run_crypto(one), std::pair{result.status, result.output});
        }
    }
    const auto events = collect(runtime, expected.size());
    for (const auto &[id, event] : events) CHECK(event.status && expected.at(id) == std::pair(*event.status, event.data));
}

// The end of a Lua state does not wait for a job, and a client has only so much memory for all of them.
void shutdown() {
    for (int i = 0; i < 4; ++i) {
        auto runtime = std::make_unique<Runtime>();
        for (int k = 0; k < 4; ++k) CHECK(runtime->run_crypto(job("argon2", "passwordsaltsalt", {2, 100000, 16384, 1, 32, 8, 8, 0, 0})) != 0);
        std::this_thread::sleep_for(std::chrono::milliseconds(i * 20));
        const auto start = Clock::now();
        runtime.reset();
        CHECK(Clock::now() - start < std::chrono::seconds(5));
    }
    Limits limits;
    limits.memory = 64 * 1024 * 1024;
    limits.crypto_memory = 32 * 1024 * 1024;
    limits.crypto_time_ms = 50;
    Runtime runtime;
    runtime.set_limits(limits);
    const crypto::Job large = job("argon2", "passwordsaltsalt", {2, 100000, 30 * 1024, 1, 32, 8, 8, 0, 0});
    CHECK(runtime.run_crypto(large) != 0 && runtime.run_crypto(large) != 0);
    CHECK(runtime.run_crypto(large) == 0);
    for (const auto &[id, event] : collect(runtime, 2)) CHECK(event.status == crypto::kStopped);
    CHECK(runtime.run_crypto(job("argon2", "passwordsaltsalt", {2, 1, 40 * 1024, 1, 32, 8, 8, 0, 0})) != 0);
    for (const auto &[id, event] : collect(runtime, 1)) CHECK(event.status == crypto::kOutOfMemory);
}

// Requests on stdin: a line "operation size-of-input count values...", then the input. Answers: status and size ( 4 bytes each ), the output.
int serve() {
#if defined(_WIN32)
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    char name[32];
    std::size_t length = 0, count = 0;
    while (std::scanf("%31s %zu %zu", name, &length, &count) == 3) {
        Values values{};
        if (count > values.size()) return 1;
        for (std::size_t i = 0; i < count; ++i) {
            if (std::scanf("%u", &values[i]) != 1) return 1;
        }
        std::getchar();
        std::string input(length, '\0');
        if (std::fread(input.data(), 1, length, stdin) != length) return 1;
        const crypto::Job one = job(name, input, values);
        if (one.operation == nullptr || one.operation->count != count) return 1;
        const crypto::Result result = crypto::process(one);
        const std::int32_t head[2] = {result.status, static_cast<std::int32_t>(result.output.size())};
        std::fwrite(head, 1, sizeof head, stdout);
        std::fwrite(result.output.data(), 1, result.output.size(), stdout);
        std::fflush(stdout);
    }
    return 0;
}

void bench() {
    const auto measure = [](const char *label, const crypto::Job &one, int times) {
        const auto start = Clock::now();
        int status = 0;
        for (int i = 0; i < times; ++i) status |= crypto::process(one).status;
        std::printf("%-28s %10.3f ms%s\n", label, std::chrono::duration<double, std::milli>(Clock::now() - start).count() / times, status == 0 ? "" : " FAILED");
        std::fflush(stdout);
    };
    measure("argon2id 64 MiB t=3 p=1", job("argon2", "passwordsaltsalt", {2, 3, 65536, 1, 32, 8, 8, 0, 0}), 5);
    measure("scrypt n=16384 r=8 p=1", job("scrypt", "passwordsaltsalt", {8, 8, 16384, 8, 1, 64}), 10);
    const std::string mib(1 << 20, 'x');
    const std::string gcm = std::string(32, 'k') + std::string(12, 'i') + mib, cbc = std::string(32, 'k') + std::string(16, 'i') + mib;
    measure("aes_gcm_encrypt 1 MiB", job("aes_gcm_encrypt", gcm, {32, 12, 0, 1 << 20}), 100);
    measure("aes_cbc_encrypt 1 MiB", job("aes_cbc_encrypt", cbc, {32, 1 << 20}), 50);
    const std::string seed(32, 's'), pair = seed + run("x25519_public", seed).output;
    measure("x25519_shared", job("x25519_shared", pair), 500);
    measure("ed25519_sign", job("ed25519_sign", seed, {0}), 500);
    const std::string proof = run("ed25519_public", seed).output + run("ed25519_sign", seed, {0}).output;
    measure("ed25519_verify", job("ed25519_verify", proof, {0}), 500);
    measure("rsa_keygen 2048", job("rsa_keygen", std::string(48, 'e'), {48, 2048, 65537}), 3);
    const Key key = make_key(2048);
    const std::string digest(32, 'd'), input = key.secret + digest;
    measure("rsa_pkcs1_sign 2048", job("rsa_pkcs1_sign", input, key.sign({0})), 50);
    const std::string check = key.open + run("rsa_pkcs1_sign", input, key.sign({0})).output + digest;
    measure("rsa_pkcs1_verify 2048", job("rsa_pkcs1_verify", check, key.verify({256, 0})), 200);
}

}  // namespace

int main(int argc, char **argv) {
    if (argc > 1 && std::strcmp(argv[1], "--serve") == 0) return serve();
    if (argc > 1 && std::strcmp(argv[1], "--bench") == 0) return bench(), failures;
    const std::pair<const char *, void (*)()> tests[] = {
        {"vectors", vectors}, {"aes", aes}, {"rsa", rsa}, {"lengths", lengths}, {"limits", limits}, {"threads", threads}, {"shutdown", shutdown},
    };
    for (const auto &[label, test] : tests) {
        if (argc > 1 && std::strcmp(argv[1], label) != 0) continue;
        const int before = failures;
        test();
        std::printf("%s: %s\n", label, failures == before ? "ok" : "FAILED");
        std::fflush(stdout);
    }
    return failures == 0 ? 0 : 1;
}

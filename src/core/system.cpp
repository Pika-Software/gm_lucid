#include "system.hpp"

#include <uv.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <utility>
#include <thread>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__APPLE__)
#include <crt_externs.h>
#else
#include <filesystem>
#endif

#if defined(__x86_64__)
#include <cpuid.h>
#elif defined(_MSC_VER)
#include <intrin.h>
#endif

namespace lucid::system {
namespace {

char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }

bool same(std::string_view a, std::string_view b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](char x, char y) { return lower(x) == lower(y); });
}

std::string trim(std::string_view text) {
    const auto begin = text.find_first_not_of(" \t\r\n"), end = text.find_last_not_of(" \t\r\n");
    return begin == std::string_view::npos ? std::string() : std::string(text.substr(begin, end - begin + 1));
}

std::vector<std::string> arguments() {
    std::vector<std::string> found;
#if defined(_WIN32)
    // options are plain words, the rules for quotes and backslashes only matter for values
    std::string word;
    bool quoted = false;
    for (const wchar_t *at = GetCommandLineW(); *at != 0; ++at) {
        if (*at == L'"') quoted = !quoted;
        else if (!quoted && (*at == L' ' || *at == L'\t')) found.push_back(std::exchange(word, {}));
        else word += *at < 128 ? static_cast<char>(*at) : '?';
    }
    found.push_back(word);
#elif defined(__APPLE__)
    for (int i = 0; i < *_NSGetArgc(); ++i) found.emplace_back((*_NSGetArgv())[i]);
#else
    std::ifstream file("/proc/self/cmdline", std::ios::binary);
    for (std::string word; std::getline(file, word, '\0');) found.push_back(word);
#endif
    return found;
}

#if defined(__x86_64__) || defined(_M_X64)

using Registers = std::array<std::uint32_t, 4>;

Registers cpuid(std::uint32_t leaf, std::uint32_t part = 0) {
    Registers r{};
#if defined(_MSC_VER)
    int values[4];
    __cpuidex(values, static_cast<int>(leaf), static_cast<int>(part));
    for (std::size_t i = 0; i < 4; ++i) r[i] = static_cast<std::uint32_t>(values[i]);
#else
    __cpuid_count(leaf, part, r[0], r[1], r[2], r[3]);
#endif
    return r;
}

// which registers the system saves
std::uint32_t saved_registers() {
#if defined(_MSC_VER)
    return static_cast<std::uint32_t>(_xgetbv(0));
#else
    std::uint32_t low = 0, high = 0;
    __asm__ volatile("xgetbv" : "=a"(low), "=d"(high) : "c"(0));
    return low;
#endif
}

void read_processor(Hardware &out) {
    if (cpuid(0x80000000)[0] >= 0x80000004) {
        char name[49] = {};
        for (std::uint32_t i = 0; i < 3; ++i) {
            const Registers r = cpuid(0x80000002 + i);
            std::memcpy(name + i * 16, r.data(), 16);
        }
        out.processor = trim(name);
    }
    const std::uint32_t last = cpuid(0)[0];
    const Registers one = cpuid(1), seven = last >= 7 ? cpuid(7) : Registers{};
    const std::uint32_t saved = one[2] >> 27 & 1 ? saved_registers() : 0;
    const bool avx = (saved & 0x06) == 0x06, avx512 = (saved & 0xE6) == 0xE6;
    const auto add = [&](const char *name, std::uint32_t bits, unsigned bit, bool usable = true) {
        if (usable && (bits >> bit & 1) != 0) out.instructions.emplace_back(name);
    };
    add("sse2", one[3], 26);
    add("sse3", one[2], 0);
    add("ssse3", one[2], 9);
    add("sse4.1", one[2], 19);
    add("sse4.2", one[2], 20);
    add("popcnt", one[2], 23);
    add("aes", one[2], 25);
    add("pclmulqdq", one[2], 1);
    add("avx", one[2], 28, avx);
    add("f16c", one[2], 29, avx);
    add("fma", one[2], 12, avx);
    add("bmi1", seven[1], 3);
    add("bmi2", seven[1], 8);
    add("sha", seven[1], 29);
    add("avx2", seven[1], 5, avx);
    add("avx512f", seven[1], 16, avx512);
    add("avx512dq", seven[1], 17, avx512);
    add("avx512bw", seven[1], 30, avx512);
    add("avx512vl", seven[1], 31, avx512);
}

#else

void read_processor(Hardware &out) {
    uv_cpu_info_t *list = nullptr;
    int count = 0;
    if (uv_cpu_info(&list, &count) != 0) return;
    if (count > 0 && list[0].model != nullptr) out.processor = trim(list[0].model);
    uv_free_cpu_info(list, count);
}

#endif

#if defined(_WIN32)

void read_graphics(Hardware &out) {
    // user32 is there in every game, but the module does not need it for anything else
    const HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (user32 == nullptr) return;
    using Enumerate = BOOL(WINAPI *)(LPCWSTR, DWORD, PDISPLAY_DEVICEW, DWORD);
    const auto enumerate = reinterpret_cast<Enumerate>(reinterpret_cast<void *>(GetProcAddress(user32, "EnumDisplayDevicesW")));
    if (enumerate == nullptr) return;
    for (DWORD i = 0; i < 64; ++i) {
        DISPLAY_DEVICEW device{};
        device.cb = sizeof(device);
        if (!enumerate(nullptr, i, &device, 0)) break;
        if ((device.StateFlags & DISPLAY_DEVICE_MIRRORING_DRIVER) != 0) continue;
        char name[512] = {};
        WideCharToMultiByte(CP_UTF8, 0, device.DeviceString, -1, name, sizeof(name) - 1, nullptr, nullptr);
        out.graphics.push_back(trim(name));  // one for every output
    }
}

#elif defined(__APPLE__)

void read_graphics(Hardware &) {}

#else

std::string first_line(const std::filesystem::path &path) {
    std::ifstream file(path);
    std::string line;
    std::getline(file, line);
    return trim(line);
}

// "10de" and "2684" to what the list of PCI devices calls them
std::string pci_name(const std::string &vendor, const std::string &device) {
    for (const char *path : {"/usr/share/hwdata/pci.ids", "/usr/share/misc/pci.ids", "/run/host/usr/share/hwdata/pci.ids", "/run/host/usr/share/misc/pci.ids"}) {
        std::ifstream file(path);
        std::string company;
        for (std::string line; std::getline(file, line);) {
            if (line.empty() || line[0] == '#') continue;
            if (line[0] != '\t') {
                if (!company.empty()) break;
                if (line.size() > 6 && line.compare(0, 4, vendor) == 0) company = trim(std::string_view(line).substr(6));
            } else if (!company.empty() && line.size() > 7 && line[1] != '\t' && line.compare(1, 4, device) == 0) {
                return company + " " + trim(std::string_view(line).substr(7));
            }
        }
    }
    return {};
}

void read_graphics(Hardware &out) {
    namespace fs = std::filesystem;
    std::error_code error;
    // the driver of NVIDIA knows its own names
    bool nvidia = false;
    for (fs::directory_iterator at("/proc/driver/nvidia/gpus", error), end; !error && at != end; at.increment(error)) {
        std::ifstream file(at->path() / "information");
        for (std::string line; std::getline(file, line);) {
            if (line.compare(0, 6, "Model:") != 0) continue;
            out.graphics.push_back(trim(std::string_view(line).substr(6)));
            nvidia = true;
        }
    }
    for (fs::directory_iterator at("/sys/class/drm", error), end; !error && at != end; at.increment(error)) {
        const std::string name = at->path().filename().string();
        if (name.compare(0, 4, "card") != 0 || name.find('-') != std::string::npos) continue;  // card0-HDMI-A-1 is an output
        const std::string vendor = first_line(at->path() / "device/vendor"), device = first_line(at->path() / "device/device");
        if (vendor.size() != 6 || device.size() != 6 || (nvidia && vendor == "0x10de")) continue;
        std::string found = pci_name(vendor.substr(2), device.substr(2));
        if (found.empty()) {
            const char *company = vendor == "0x1002" ? "AMD" : vendor == "0x8086" ? "Intel" : vendor == "0x10de" ? "NVIDIA" : "PCI";
            found = std::string(company) + " " + vendor.substr(2) + ":" + device.substr(2);
        }
        out.graphics.push_back(std::move(found));
    }
}

#endif

Hardware read() {
    Hardware out;
    out.threads = std::thread::hardware_concurrency();
    out.memory = uv_get_total_memory();
    read_processor(out);
    read_graphics(out);
    // a card can have several outputs or nodes
    std::vector<std::string> unique;
    for (std::string &name : out.graphics) {
        if (!name.empty() && std::find(unique.begin(), unique.end(), name) == unique.end()) unique.push_back(std::move(name));
    }
    out.graphics = std::move(unique);
    return out;
}

}  // namespace

bool has_option(std::string_view option) {
    static const std::vector<std::string> all = arguments();
    return std::any_of(all.begin(), all.end(), [&](const std::string &word) { return same(word, option); });
}

const Hardware &hardware() {
    static const Hardware found = read();
    return found;
}

}  // namespace lucid::system

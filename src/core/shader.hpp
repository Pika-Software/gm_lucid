#pragma once

#include <atomic>
#include <string>
#include <string_view>

// HLSL to Direct3D 9 bytecode. The compiler is a library of its own next to this module, `lucid_shader_<platform>.dll`: vkd3d
// is LGPL and has to stay replaceable. lucid works without it.
namespace lucid::shader {

// Loads the library with the first call, it stays loaded.
bool available();

struct Result {
    bool failed = false;
    std::string output{};
    std::string messages{};  // warnings, or why it failed
};

// `request` is described in modules/shadercompiler/README.md. Calls share nothing and can run in any thread. Never throws.
Result compile(std::string_view request, const std::atomic<bool> &stop) noexcept;

}  // namespace lucid::shader

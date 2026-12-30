# FastNoise Lite, one header. Also used by modules/procedural.
include(FetchContent)
FetchContent_Declare(fastnoiselite
    URL https://github.com/Auburn/FastNoiseLite/archive/refs/tags/v1.1.1.tar.gz
    URL_HASH SHA256=8b1d439af1ae88eaf8d3d0838540796dfc92ddd216230b2816f0c5bcbb3c9824)
FetchContent_MakeAvailable(fastnoiselite)
# its hashes overflow, and a fused multiply-add would give other worlds
if(MSVC)
    set(LUCID_NOISE_OPTIONS /fp:precise)
else()
    set(LUCID_NOISE_OPTIONS -fwrapv -ffp-contract=off)
endif()

# Dreamwork used the Rust version before, which rounds a bit differently at a few places. Its worlds have to stay the same.
set(LUCID_NOISE_INCLUDE ${CMAKE_CURRENT_BINARY_DIR}/noise)
file(READ ${fastnoiselite_SOURCE_DIR}/Cpp/FastNoiseLite.h noise_header)
function(noise_patch before after)
    string(FIND "${noise_header}" "${before}" at)
    if(at EQUAL -1)
        message(FATAL_ERROR "FastNoiseLite.h has changed: ${before}")
    endif()
    string(REPLACE "${before}" "${after}" noise_header "${noise_header}")
    set(noise_header "${noise_header}" PARENT_SCOPE)
endfunction()
noise_patch("a += (0.75f - ax0) - (ay0 + az0);" "a = a + (0.75f - ax0) - (ay0 + az0);")
foreach(axis x y z)
    noise_patch("b -= ${axis}NSign * 2 * ${axis}1;" "b = a + a${axis}0 + a${axis}0 - 1;")
endforeach()
set(modified "// 2D OpenSimplex2S case is a modified 2D simplex noise.\n\n        const")
noise_patch("${modified} FNfloat SQRT3 = (FNfloat)1.7320508075688772935274463415059;\n        const FNfloat G2"
    "${modified} float SQRT3 = 1.7320508075688772935274463415059f;\n        const float G2")
file(CONFIGURE OUTPUT ${LUCID_NOISE_INCLUDE}/FastNoiseLite.h CONTENT "${noise_header}" @ONLY)

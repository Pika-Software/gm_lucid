# The noise of lucid ( src/core ) as a WebAssembly module. Used by scripts/build.sh.
cmake_minimum_required(VERSION 3.24)
project(procedural LANGUAGES CXX)

if(NOT EMSCRIPTEN)
    message(FATAL_ERROR "use scripts/build.sh")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# GMod's Chromium is 86: no SIMD, reference types or exceptions
set(features -O3 -mcpu=mvp -msign-ext -mnontrapping-fptoint -mbulk-memory -mmutable-globals)

set(core ../../src/core)
include(../../cmake/noise.cmake)
add_executable(procedural src/exports.cpp ${core}/noise.cpp)
set_target_properties(procedural PROPERTIES SUFFIX .wasm)
target_include_directories(procedural PRIVATE ${core} ${LUCID_NOISE_INCLUDE})
target_compile_options(procedural PRIVATE ${features} ${LUCID_NOISE_OPTIONS} -Wall -Wextra -fno-exceptions -fno-rtti)
target_link_options(procedural PRIVATE ${features}
    --no-entry -sSTANDALONE_WASM -sALLOW_MEMORY_GROWTH -sMAXIMUM_MEMORY=2GB -sINITIAL_MEMORY=10485760 -sSTACK_SIZE=131072 -sMIN_CHROME_VERSION=86
    -sEXPORTED_FUNCTIONS=_fill,_scatter,_output_ptr)

# The light compiler of lucid ( src/core ) as a WebAssembly module. Used by scripts/build.sh.
cmake_minimum_required(VERSION 3.24)
project(lightcompiler LANGUAGES CXX)

if(NOT EMSCRIPTEN)
    message(FATAL_ERROR "use scripts/build.sh")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# GMod's Chromium is 86: no SIMD, reference types or exceptions
set(features -O3 -mcpu=mvp -msign-ext -mnontrapping-fptoint -mbulk-memory -mmutable-globals)

set(core ../../src/core)
add_executable(lightcompiler src/exports.cpp ${core}/light.cpp ${core}/rays.cpp)
set_target_properties(lightcompiler PROPERTIES SUFFIX .wasm)
target_include_directories(lightcompiler PRIVATE ${core})
target_compile_options(lightcompiler PRIVATE ${features} -Wall -Wextra -fno-exceptions -fno-rtti)
target_link_options(lightcompiler PRIVATE ${features}
    --no-entry -sSTANDALONE_WASM -sALLOW_MEMORY_GROWTH -sMAXIMUM_MEMORY=2GB -sINITIAL_MEMORY=1048576 -sSTACK_SIZE=131072 -sMIN_CHROME_VERSION=86
    -sEXPORTED_FUNCTIONS=_lc_alloc,_lc_free,_lc_change,_lc_bake,_lc_output_ptr,_lc_output_len)

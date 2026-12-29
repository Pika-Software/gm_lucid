# The codecs of lucid ( src/core ) as a WebAssembly module. Used by scripts/build.sh.
cmake_minimum_required(VERSION 3.24)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()
project(compress LANGUAGES C CXX)

if(NOT EMSCRIPTEN)
    message(FATAL_ERROR "use scripts/build.sh")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# GMod's Chromium is 86: no SIMD, reference types or exceptions
set(features -O2 -mcpu=mvp -msign-ext -mnontrapping-fptoint -mbulk-memory -mmutable-globals)
add_compile_options(${features})

include(FetchContent)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(WITH_OPTIM OFF CACHE BOOL "" FORCE)
include(../../cmake/codecs.cmake)

set(core ../../src/core)
add_executable(compress src/exports.cpp ${core}/codec.cpp ${core}/lzw.cpp)
set_target_properties(compress PROPERTIES SUFFIX .wasm)
target_include_directories(compress PRIVATE ${core})
target_compile_options(compress PRIVATE -Wall -Wextra -fno-exceptions -fno-rtti)
target_link_libraries(compress PRIVATE ZLIB::ZLIB liblzma lucid_lz4)
target_link_options(compress PRIVATE ${features}
    --no-entry -sSTANDALONE_WASM -sALLOW_MEMORY_GROWTH -sINITIAL_MEMORY=1048576 -sSTACK_SIZE=131072 -sMIN_CHROME_VERSION=86
    -sEXPORTED_FUNCTIONS=_prepare,_process,_set_limit,_output_ptr,_output_len,_consumed)

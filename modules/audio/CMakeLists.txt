# The decoders and encoders for sounds of lucid ( src/core ) as a WebAssembly module. Used by scripts/build.sh.
cmake_minimum_required(VERSION 3.24)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()
project(audio LANGUAGES C CXX)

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
set(OPUS_DISABLE_INTRINSICS ON CACHE BOOL "" FORCE)
include(../../cmake/audio_codecs.cmake)
# src/exports.cpp has one that needs no files
target_compile_definitions(opus PRIVATE OVERRIDE_celt_fatal)

set(core ../../src/core)
add_executable(audio src/exports.cpp src/system.c ${core}/audio_decode.cpp ${core}/audio_encode.cpp)
set_target_properties(audio PROPERTIES SUFFIX .wasm)
target_include_directories(audio PRIVATE ${core})
target_compile_options(audio PRIVATE -Wall -Wextra $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions -fno-rtti>)
target_link_libraries(audio PRIVATE lucid_audio_codecs)
target_link_options(audio PRIVATE ${features}
    --no-entry -sSTANDALONE_WASM -sALLOW_MEMORY_GROWTH -sMAXIMUM_MEMORY=2GB -sINITIAL_MEMORY=4194304 -sSTACK_SIZE=1048576 -sMIN_CHROME_VERSION=86
    -sEXPORTED_FUNCTIONS=_audio_alloc,_audio_free,_audio_decode,_audio_encode,_audio_rate,_audio_channels,_audio_output_ptr,_audio_output_len,_audio_output_free)

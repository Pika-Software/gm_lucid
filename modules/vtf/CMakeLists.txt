# The image converter of lucid ( src/core ) as a WebAssembly module. Used by scripts/build.sh.
cmake_minimum_required(VERSION 3.24)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()
project(texconv LANGUAGES C CXX)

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
set(WEBP_ENABLE_SIMD OFF CACHE BOOL "" FORCE)
include(../../cmake/codecs.cmake)
include(../../cmake/image.cmake)

set(core ../../src/core)
list(TRANSFORM LUCID_IMAGE_SOURCES PREPEND ${core}/)
add_executable(texconv src/exports.cpp ${LUCID_IMAGE_SOURCES} ${core}/codec.cpp ${core}/lzw.cpp ${core}/checksum.cpp)
set_target_properties(texconv PROPERTIES SUFFIX .wasm)
target_include_directories(texconv PRIVATE ${core})
target_compile_options(texconv PRIVATE -Wall -Wextra $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions -fno-rtti>)
# the compressor of blocks gains from it
set_source_files_properties(${core}/image_blocks.cpp PROPERTIES COMPILE_OPTIONS -O3)
target_link_libraries(texconv PRIVATE ZLIB::ZLIB liblzma lucid_lz4 lucid_xxhash lucid_wuffs webp webpdemux)
target_link_options(texconv PRIVATE ${features}
    --no-entry -sSTANDALONE_WASM -sALLOW_MEMORY_GROWTH -sMAXIMUM_MEMORY=2GB -sINITIAL_MEMORY=1048576 -sSTACK_SIZE=262144 -sMIN_CHROME_VERSION=86
    -sEXPORTED_FUNCTIONS=_tc_alloc,_tc_free,_tc_convert,_tc_output_ptr,_tc_output_len,_tc_output_free)

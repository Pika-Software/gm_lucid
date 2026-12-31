# Images. Also used by modules/image. Files of any server get into these decoders: Wuffs is checked for memory errors by its compiler.
set(WUFFS_COMMIT 04a296e3ba98e00bcf0476f23a996e409eddc5c6)
FetchContent_Declare(wuffs
    URL https://raw.githubusercontent.com/google/wuffs-mirror-release-c/${WUFFS_COMMIT}/release/c/wuffs-v0.4.c
    URL_HASH SHA256=5b2475dcc2488cace29dc9e62d94b509c2176b8a5e0529387c8c4d369784ad6b
    DOWNLOAD_NO_EXTRACT ON)
FetchContent_Declare(stb
    URL https://raw.githubusercontent.com/nothings/stb/21866938dc8288aec83f31bb02e655a0d3847cd7/stb_image_write.h
    URL_HASH SHA256=5d89edc8bffd848f3e138b2a1dbec67aadbed591894bde16ade7c83dc233af9b
    DOWNLOAD_NO_EXTRACT ON)
foreach(option ANIM_UTILS CWEBP DWEBP GIF2WEBP IMG2WEBP VWEBP WEBPINFO LIBWEBPMUX WEBPMUX EXTRAS)
    set(WEBP_BUILD_${option} OFF CACHE BOOL "" FORCE)
endforeach()
set(WEBP_USE_THREAD OFF CACHE BOOL "" FORCE)
FetchContent_Declare(webp
    URL https://github.com/webmproject/libwebp/archive/refs/tags/v1.6.0.tar.gz
    URL_HASH SHA256=93a852c2b3efafee3723efd4636de855b46f9fe1efddd607e1f42f60fc8f2136
    EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(wuffs stb webp)

# one file that is its own header
file(CONFIGURE OUTPUT ${CMAKE_BINARY_DIR}/wuffs/wuffs.h CONTENT "#include \"${wuffs_SOURCE_DIR}/wuffs-v0.4.c\"\n")
file(CONFIGURE OUTPUT ${CMAKE_BINARY_DIR}/wuffs/wuffs.c CONTENT "#define WUFFS_IMPLEMENTATION\n#include <wuffs.h>\n")
file(CONFIGURE OUTPUT ${CMAKE_BINARY_DIR}/wuffs/stb.c CONTENT "#define STB_IMAGE_WRITE_IMPLEMENTATION\n#include <stb_image_write.h>\n")
add_library(lucid_wuffs STATIC ${CMAKE_BINARY_DIR}/wuffs/wuffs.c ${CMAKE_BINARY_DIR}/wuffs/stb.c)
target_include_directories(lucid_wuffs SYSTEM PUBLIC ${CMAKE_BINARY_DIR}/wuffs ${stb_SOURCE_DIR})
target_compile_definitions(lucid_wuffs PUBLIC STBI_WRITE_NO_STDIO PRIVATE
    WUFFS_CONFIG__MODULES WUFFS_CONFIG__MODULE__BASE WUFFS_CONFIG__MODULE__ADLER32 WUFFS_CONFIG__MODULE__CRC32 WUFFS_CONFIG__MODULE__DEFLATE
    WUFFS_CONFIG__MODULE__ZLIB WUFFS_CONFIG__MODULE__GIF WUFFS_CONFIG__MODULE__JPEG WUFFS_CONFIG__MODULE__PNG
    WUFFS_CONFIG__DST_PIXEL_FORMAT__ENABLE_ALLOWLIST WUFFS_CONFIG__DST_PIXEL_FORMAT__ALLOW_RGBA_NONPREMUL)

set(LUCID_IMAGE_SOURCES image.cpp image_files.cpp image_vtf.cpp image_blocks.cpp)

# Compression and checksums, all static and in every build. zlib-ng has the API of zlib, curl uses the same copy.
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(ZLIB_COMPAT ON CACHE BOOL "" FORCE)
set(WITH_GZFILEOP OFF CACHE BOOL "" FORCE)
FetchContent_Declare(zlib
    URL https://github.com/zlib-ng/zlib-ng/archive/refs/tags/2.3.3.tar.gz
    URL_HASH SHA256=f9c65aa9c852eb8255b636fd9f07ce1c406f061ec19a2e7d508b318ca0c907d1
    OVERRIDE_FIND_PACKAGE)
FetchContent_MakeAvailable(zlib)
# imported, not an alias: curl exports what it links and only imported targets may stay outside of that
add_library(ZLIB::ZLIB INTERFACE IMPORTED GLOBAL)
target_link_libraries(ZLIB::ZLIB INTERFACE zlib-ng)

# only .lzma, without threads and tools
foreach(option XZ_NLS XZ_DOXYGEN XZ_DOC XZ_MICROLZMA_ENCODER XZ_MICROLZMA_DECODER XZ_LZIP_DECODER XZ_TOOL_XZDEC
        XZ_TOOL_LZMADEC XZ_TOOL_LZMAINFO XZ_TOOL_XZ XZ_TOOL_SCRIPTS)
    set(${option} OFF CACHE BOOL "" FORCE)
endforeach()
set(XZ_SANDBOX no CACHE STRING "" FORCE)
set(XZ_THREADS no CACHE STRING "" FORCE)
set(XZ_CHECKS crc32 CACHE STRING "" FORCE)
set(XZ_ENCODERS lzma1 CACHE STRING "" FORCE)
set(XZ_DECODERS lzma1 CACHE STRING "" FORCE)
FetchContent_Declare(xz
    URL https://github.com/tukaani-project/xz/releases/download/v5.8.5/xz-5.8.5.tar.xz
    URL_HASH SHA256=753b33d20371fc0765e202763ef7771000b255fcb0b73951cf8c2baa86be47d2)

# one file each, their own build files are not needed: SOURCE_SUBDIR has none
FetchContent_Declare(lz4
    URL https://github.com/lz4/lz4/releases/download/v1.12.0/lz4-1.12.0.tar.gz
    URL_HASH SHA256=90da509d3f0e5d4c6457ab1046a32c986a8e0785ab899086df1cffbcc2220954
    SOURCE_SUBDIR lib)
FetchContent_Declare(xxhash
    URL https://github.com/Cyan4973/xxHash/archive/refs/tags/v0.8.4.tar.gz
    URL_HASH SHA256=5738270935e7c3d38a79b3adf7c9692566ce7895a25f67de43ad52ab504acd32
    SOURCE_SUBDIR doc)
FetchContent_MakeAvailable(xz lz4 xxhash)

# liblzma tells its headers only to those who install it
target_include_directories(liblzma SYSTEM INTERFACE $<BUILD_INTERFACE:${xz_SOURCE_DIR}/src/liblzma/api>)
# lz4 has an old xxhash.h next to its own header, nobody may find that one
file(COPY ${lz4_SOURCE_DIR}/lib/lz4.h DESTINATION ${CMAKE_BINARY_DIR}/lz4)
add_library(lucid_lz4 STATIC ${lz4_SOURCE_DIR}/lib/lz4.c)
target_include_directories(lucid_lz4 SYSTEM PUBLIC ${CMAKE_BINARY_DIR}/lz4)
add_library(lucid_xxhash INTERFACE)
target_include_directories(lucid_xxhash SYSTEM INTERFACE ${xxhash_SOURCE_DIR})

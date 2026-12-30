# The jobs of modules/crypto as native code. The versions are the ones of modules/crypto/scripts/build.sh.
FetchContent_Declare(argon2
    URL https://github.com/P-H-C/phc-winner-argon2/archive/f57e61e19229e23c4445b85494dbf7c07de721cb.tar.gz
    URL_HASH SHA256=ac8c1d819a3b5da231b6549d79e02d0d41dc29469bd0dae94e775c62cb369e0a
    SOURCE_SUBDIR none)
FetchContent_Declare(monocypher
    URL https://github.com/LoupVaillant/Monocypher/archive/refs/tags/4.0.2.tar.gz
    URL_HASH SHA256=bc1ca30b1b2654e4e7daf2492c0d204200e55137f23fda6b7142fd7d523bd6b4
    SOURCE_SUBDIR none)
# it has no archive of this commit
FetchContent_Declare(bearssl
    GIT_REPOSITORY https://www.bearssl.org/git/BearSSL
    GIT_TAG 7bea48e5e850ab4cafbe68d3765cdaba13a86d6f
    SOURCE_SUBDIR none)
FetchContent_MakeAvailable(argon2 monocypher bearssl)

set(crypto ${CMAKE_CURRENT_SOURCE_DIR}/modules/crypto/src)

# the linker takes what is used
foreach(folder aead codec hash int mac rand rsa symcipher)
    file(GLOB found ${bearssl_SOURCE_DIR}/src/${folder}/*.c)
    list(APPEND bearssl_sources ${found})
endforeach()
add_library(lucid_bearssl STATIC ${bearssl_sources})
target_include_directories(lucid_bearssl SYSTEM PUBLIC ${bearssl_SOURCE_DIR}/inc PRIVATE ${bearssl_SOURCE_DIR}/src)

# with SSE2, and once more with AVX2 for the processors that have it. Their names are too common for a static library.
set(argon2_names ARGON2_NO_THREADS initialize=dw_argon2_initialize finalize=dw_argon2_finalize)
set(argon2_folders ${argon2_SOURCE_DIR}/include ${argon2_SOURCE_DIR}/src)
add_library(lucid_argon2_avx2 OBJECT ${argon2_SOURCE_DIR}/src/opt.c)
target_compile_definitions(lucid_argon2_avx2 PRIVATE ${argon2_names} fill_segment=dw_fill_segment_avx2)
target_compile_options(lucid_argon2_avx2 PRIVATE $<IF:$<C_COMPILER_ID:MSVC>,/arch:AVX2,-mavx2>)
target_include_directories(lucid_argon2_avx2 SYSTEM PRIVATE ${argon2_folders})

add_library(lucid_crypto STATIC src/core/crypto.cpp
    ${crypto}/dw_argon2.c ${crypto}/dw_scrypt.c ${crypto}/dw_aes.c ${crypto}/dw_curve25519.c ${crypto}/dw_rsa.c
    ${argon2_SOURCE_DIR}/src/argon2.c ${argon2_SOURCE_DIR}/src/core.c ${argon2_SOURCE_DIR}/src/opt.c ${argon2_SOURCE_DIR}/src/blake2/blake2b.c
    ${monocypher_SOURCE_DIR}/src/monocypher.c ${monocypher_SOURCE_DIR}/src/optional/monocypher-ed25519.c
    $<TARGET_OBJECTS:lucid_argon2_avx2>)
target_compile_definitions(lucid_crypto PRIVATE DW_NATIVE ${argon2_names})
target_include_directories(lucid_crypto PRIVATE ${crypto})
target_include_directories(lucid_crypto SYSTEM PRIVATE ${argon2_folders} ${monocypher_SOURCE_DIR}/src ${monocypher_SOURCE_DIR}/src/optional)
target_link_libraries(lucid_crypto PRIVATE lucid_bearssl lucid_options)
# warnings about code that is not ours
if(NOT MSVC)
    set_source_files_properties(${argon2_SOURCE_DIR}/src/core.c ${monocypher_SOURCE_DIR}/src/optional/monocypher-ed25519.c PROPERTIES COMPILE_OPTIONS "-w")
endif()

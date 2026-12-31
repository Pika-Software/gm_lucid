# Decoders and encoders for sounds. Also used by modules/audio.
# Sounds of any server get into these decoders, so for Vorbis and Opus the ones of Xiph, which are fuzzed all the time.
FetchContent_Declare(ogg
    URL https://github.com/xiph/ogg/releases/download/v1.3.6/libogg-1.3.6.tar.gz
    URL_HASH SHA256=83e6704730683d004d20e21b8f7f55dcb3383cdf84c0daedf30bde175f774638
    SOURCE_SUBDIR none)
# after 1.3.7, the last release: the encoder read behind a table, the decoder has checks for damaged files
FetchContent_Declare(vorbis
    URL https://github.com/xiph/vorbis/archive/1b75110b5a2754ba1931d82dd83cb822b266a21d.tar.gz
    URL_HASH SHA256=bd0f08c8a63debdce27dd71de7d953f9c92e410d1cfe263220bcb49fff2ab749
    SOURCE_SUBDIR none)
FetchContent_Declare(opus
    URL https://downloads.xiph.org/releases/opus/opus-1.6.1.tar.gz
    URL_HASH SHA256=6ffcb593207be92584df15b32466ed64bbec99109f007c82205f0194572411a1
    EXCLUDE_FROM_ALL)
FetchContent_Declare(opusfile
    URL https://github.com/xiph/opusfile/releases/download/v0.12/opusfile-0.12.tar.gz
    URL_HASH SHA256=118d8601c12dd6a44f52423e68ca9083cc9f2bfe72da7a8c1acb22a80ae3550b
    SOURCE_SUBDIR none)
FetchContent_Declare(drlibs
    URL https://github.com/mackron/dr_libs/archive/dfbebc36e7a17a0f9511798c1bd77d96f0e74413.tar.gz
    URL_HASH SHA256=3b985f8c14fd34718ba209f8df265f49bdbd0800e51b6fec559e4ecfd98d2261
    SOURCE_SUBDIR none)
# dr_flac reads it, this one writes
FetchContent_Declare(flac
    URL https://github.com/xiph/flac/releases/download/1.5.0/flac-1.5.0.tar.xz
    URL_HASH SHA256=f2c1c76592a82ffff8413ba3c4a1299b6c7ab06c734dee03fd88630485c2b920
    SOURCE_SUBDIR none)
set(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(ogg vorbis opus opusfile drlibs flac)

file(WRITE ${CMAKE_BINARY_DIR}/ogg/ogg/config_types.h "#include <stdint.h>
typedef int16_t ogg_int16_t;
typedef uint16_t ogg_uint16_t;
typedef int32_t ogg_int32_t;
typedef uint32_t ogg_uint32_t;
typedef int64_t ogg_int64_t;
typedef uint64_t ogg_uint64_t;
")
set(vorbis ${vorbis_SOURCE_DIR}/lib)
add_library(lucid_audio_codecs STATIC ${ogg_SOURCE_DIR}/src/bitwise.c ${ogg_SOURCE_DIR}/src/framing.c
    ${vorbis}/mdct.c ${vorbis}/smallft.c ${vorbis}/block.c ${vorbis}/envelope.c ${vorbis}/window.c ${vorbis}/lsp.c ${vorbis}/lpc.c
    ${vorbis}/analysis.c ${vorbis}/synthesis.c ${vorbis}/psy.c ${vorbis}/info.c ${vorbis}/floor1.c ${vorbis}/floor0.c ${vorbis}/res0.c
    ${vorbis}/mapping0.c ${vorbis}/registry.c ${vorbis}/codebook.c ${vorbis}/sharedbook.c ${vorbis}/lookup.c ${vorbis}/bitrate.c
    ${vorbis}/vorbisfile.c ${vorbis}/vorbisenc.c
    ${opusfile_SOURCE_DIR}/src/info.c ${opusfile_SOURCE_DIR}/src/internal.c ${opusfile_SOURCE_DIR}/src/opusfile.c ${opusfile_SOURCE_DIR}/src/stream.c
    ${CMAKE_CURRENT_LIST_DIR}/../src/core/audio_libraries.c)
target_include_directories(lucid_audio_codecs SYSTEM PUBLIC ${CMAKE_BINARY_DIR}/ogg ${ogg_SOURCE_DIR}/include ${vorbis_SOURCE_DIR}/include
    ${opusfile_SOURCE_DIR}/include ${opus_SOURCE_DIR}/include ${drlibs_SOURCE_DIR} PRIVATE ${vorbis})
target_compile_definitions(lucid_audio_codecs PUBLIC DR_WAV_NO_STDIO DR_MP3_NO_STDIO DR_FLAC_NO_STDIO OV_EXCLUDE_STATIC_CALLBACKS)
if(NOT MSVC)
    target_compile_options(lucid_audio_codecs PRIVATE -w)
endif()

# Only what the encoder needs, its own build wants to know much about the system. Without AVX: MinGW does not keep its values aligned.
set(flac ${flac_SOURCE_DIR}/src/libFLAC)
add_library(lucid_flac STATIC ${flac}/bitmath.c ${flac}/bitreader.c ${flac}/bitwriter.c ${flac}/cpu.c ${flac}/crc.c ${flac}/fixed.c
    ${flac}/fixed_intrin_sse2.c ${flac}/fixed_intrin_ssse3.c ${flac}/fixed_intrin_sse42.c ${flac}/float.c ${flac}/format.c ${flac}/lpc.c
    ${flac}/lpc_intrin_sse2.c ${flac}/lpc_intrin_sse41.c ${flac}/md5.c ${flac}/memory.c ${flac}/stream_decoder.c ${flac}/stream_encoder.c
    ${flac}/stream_encoder_intrin_sse2.c ${flac}/stream_encoder_intrin_ssse3.c ${flac}/stream_encoder_framing.c ${flac}/window.c
    $<$<BOOL:${WIN32}>:${flac_SOURCE_DIR}/src/share/win_utf8_io/win_utf8_io.c>)
target_include_directories(lucid_flac SYSTEM PUBLIC ${flac_SOURCE_DIR}/include PRIVATE ${flac}/include)
target_compile_definitions(lucid_flac PUBLIC FLAC__NO_DLL PRIVATE PACKAGE_VERSION="1.5.0" FLAC__HAS_OGG=0 HAVE_LROUND=1 HAVE_STDINT_H=1 HAVE_INTTYPES_H=1 HAVE_FSEEKO=1
    ENABLE_64_BIT_WORDS=1)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|amd64")
    target_compile_definitions(lucid_flac PRIVATE FLAC__HAS_X86INTRIN=1 FLAC__ALIGN_MALLOC_DATA=1 $<$<NOT:$<BOOL:${MSVC}>>:HAVE_CPUID_H=1>)
endif()
if(NOT MSVC)
    target_compile_options(lucid_flac PRIVATE -w)
endif()
target_link_libraries(lucid_audio_codecs PUBLIC opus lucid_flac $<$<BOOL:${UNIX}>:m>)

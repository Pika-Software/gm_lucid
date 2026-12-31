# Steam Audio and the output to the sound card, audio_codecs.cmake has the decoders and encoders.

# Its own build needs a CMake before 4 and downloads much that is not needed here: Embree, IPP, OpenCL, GPU libraries and files with
# measured heads ( SOFA ). cmake/steamaudio has the headers that flatc makes of its schemas.
FetchContent_Declare(steamaudio
    URL https://github.com/ValveSoftware/steam-audio/archive/refs/tags/v4.8.1.tar.gz
    URL_HASH SHA256=a685cc0eedc45a58aa2a994b6597387babdc67cb1e31d9a5d3ba298238ab08d5
    SOURCE_SUBDIR none)
FetchContent_Declare(flatbuffers
    URL https://github.com/google/flatbuffers/archive/6df40a2471737b27271bdd9b900ab5f3aec746c7.tar.gz
    URL_HASH SHA256=4aa372a30703e1801514c95281966bbd7c8fb4029ab73af0d911d43ef1d3ab11
    SOURCE_SUBDIR none)
FetchContent_Declare(pffft
    URL https://github.com/marton78/pffft/archive/e0bf595c98ded55cc457a371c1b29c8cab552628.tar.gz
    URL_HASH SHA256=d80286fbbe128fcad14140d7c77e27d063c2388a898c130f7c2d63c25b55cdcd
    SOURCE_SUBDIR none)
FetchContent_MakeAvailable(steamaudio flatbuffers pffft)

# an operator that nothing uses and that can't work, clang 23 does not take it any more
file(READ ${flatbuffers_SOURCE_DIR}/include/flatbuffers/flatbuffers.h text)
set(changed "${text}")
string(REPLACE "      buf_ = other.buf_;\n      return *this;" "      return *this;" changed "${text}")
if(NOT changed STREQUAL text)
    file(WRITE ${flatbuffers_SOURCE_DIR}/include/flatbuffers/flatbuffers.h "${changed}")
endif()

add_library(lucid_pffft STATIC ${pffft_SOURCE_DIR}/pffft.c ${pffft_SOURCE_DIR}/pffft_common.c)
target_include_directories(lucid_pffft SYSTEM PUBLIC ${pffft_SOURCE_DIR})

# A copy with a few changes, made anew when this file changes.
file(SHA256 ${CMAKE_CURRENT_LIST_FILE} version)
string(SUBSTRING ${version} 0 8 version)
set(phonon ${CMAKE_BINARY_DIR}/steamaudio-${version})
if(NOT EXISTS ${phonon}/changed)
    file(GLOB sources ${steamaudio_SOURCE_DIR}/core/src/core/*.cpp ${steamaudio_SOURCE_DIR}/core/src/core/*.h ${steamaudio_SOURCE_DIR}/core/src/core/*.inl)
    list(FILTER sources EXCLUDE REGEX "/(embree_|radeonrays_|opencl_|tan_|ipp_|ffts_|vdsp_|hrtf2sh|octree_|pch\\.cpp|sofa_)[a-z_0-9]*\\.cpp$|/(hrtf2sh|octree_probes|pch|library)\\.cpp$")
    file(COPY ${sources} ${steamaudio_SOURCE_DIR}/core/src/core/sh DESTINATION ${phonon})

    function(phonon_change name from to)
        file(READ ${phonon}/${name} text)
        string(REPLACE "${from}" "${to}" changed "${text}")
        if(changed STREQUAL text)
            message(FATAL_ERROR "${name} of Steam Audio has no \"${from}\"")
        endif()
        file(WRITE ${phonon}/${name} "${changed}")
    endfunction()

    # The delays of a reverb are random: rand() belongs to the game, and the same seed has to give the same reverb.
    phonon_change(reverb_effect.cpp "rand() % 101" "static_cast<int>(lucid_reverb_random() % 101)")
    phonon_change(reverb_effect.cpp "\nnamespace ipl {\n" "\nunsigned lucid_reverb_random();\n\nnamespace ipl {\n")
    # A reset has to clear the filters too, else the end of the old tail comes back.
    phonon_change(reverb_effect.cpp "    mCurrent = 0;\n    mIsFirstFrame = true;\n" "    for (auto i = 0; i < kNumDelays; ++i)
        for (auto j = 0; j < Bands::kNumBands; ++j)
            for (auto k = 0; k < 2; ++k)
                mAbsorptive[i][j][k].reset();
    for (auto i = 0; i < Bands::kNumBands; ++i)
        for (auto k = 0; k < 2; ++k)
            mToneCorrection[i][k].reset();
    mXOld.zero();
    mXNew.zero();
    mCurrent = 0;
    mIsFirstFrame = true;
")
    # A mesh can make a tree of any depth, but the stacks for it have 128 places. From depth 64 on every split is in the middle.
    phonon_change(bvh.h "bestSplit(GrowableBox* leafNodes," "bestSplit(int32_t depth, GrowableBox* leafNodes,")
    phonon_change(bvh.cpp "bestSplit(GrowableBox* leafNodes," "bestSplit(int32_t depth, GrowableBox* leafNodes,")
    phonon_change(bvh.cpp "= bestSplit(leafNodes.data()" "= bestSplit(task.depth, leafNodes.data()")
    phonon_change(bvh.cpp "auto split = sahSplit(leafNodes, leafIndices, centroids, surfaceAreas, boundingBox, startIndex, endIndex)"
        "auto split = depth < 64 ? sahSplit(leafNodes, leafIndices, centroids, surfaceAreas, boundingBox, startIndex, endIndex) : Split{ -1, -1 }")
    phonon_change(bvh.cpp "static_cast<int32_t>(leafNodes.size(0)) - 1, 1 }" "static_cast<int32_t>(leafNodes.size(0)) - 1, 1, 0 }")
    phonon_change(bvh.cpp "task.leftChildIndex + 2 * split.index }" "task.leftChildIndex + 2 * split.index, task.depth + 1 }")
    phonon_change(bvh.cpp "task.leftChildIndex + 2 }" "task.leftChildIndex + 2, task.depth + 1 }")
    phonon_change(bvh.cpp "    int32_t leftChildIndex;\n};" "    int32_t leftChildIndex;\n    int32_t depth;\n};")
    # several threads can have something to say
    phonon_change(log.cpp "static char k" "static thread_local char k")
    # nothing of it is exported from the module
    phonon_change(phonon.h "__declspec(dllexport)" "")
    phonon_change(phonon.h "__attribute__((visibility(\"default\")))" "")
    # these are for the compiler of Microsoft, GCC has them for Windows as well
    phonon_change(float4.h "#if defined(IPL_OS_WINDOWS)" "#if defined(_MSC_VER) && !defined(__clang__)")
    foreach(name log.cpp library.h pch.h)
        phonon_change(${name} "<Windows.h>" "<windows.h>")
    endforeach()
    # Clang only takes it at functions
    phonon_change(iir.h "(IPL_FLOAT8_ATTR IIRFilterer::*" "(IIRFilterer::*")
    phonon_change(pch.h "#include <codecvt>" "#include <codecvt>\n#include <locale>")
    phonon_change(pch.h "#include <mysofa.h>" "")
    phonon_change(pch.h "#include <delayimp.h>" "")
    file(TOUCH ${phonon}/changed)
endif()
file(GLOB phonon_sources ${phonon}/*.cpp)
# not with MinGW: it does not keep values of AVX aligned on the stack of Windows
if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|amd64")
    set(LUCID_X64 ON)
else()
    list(FILTER phonon_sources EXCLUDE REGEX "/float8_")
endif()

add_library(lucid_phonon STATIC ${phonon_sources} ${phonon}/sh/spherical_harmonics.cc)
target_include_directories(lucid_phonon SYSTEM PUBLIC ${phonon} ${CMAKE_CURRENT_LIST_DIR}/steamaudio PRIVATE ${flatbuffers_SOURCE_DIR}/include)
target_compile_definitions(lucid_phonon PRIVATE STEAMAUDIO_BUILDING_CORE IPL_DISABLE_SOFA $<$<AND:$<BOOL:${LUCID_X64}>,$<NOT:$<BOOL:${MINGW}>>>:IPL_ENABLE_FLOAT8>)
target_precompile_headers(lucid_phonon PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${phonon}/pch.h>)
if(WIN32)
    target_compile_definitions(lucid_phonon PRIVATE WIN32 WINDOWS UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS WIN32_LEAN_AND_MEAN NOMINMAX)
endif()
if(MSVC)
    set_source_files_properties(${phonon}/float8_iir.cpp ${phonon}/float8_delay.cpp ${phonon}/float8_reverb_effect.cpp PROPERTIES COMPILE_OPTIONS /arch:AVX)
else()
    target_compile_options(lucid_phonon PRIVATE -w)
endif()
target_link_libraries(lucid_phonon PRIVATE lucid_pffft)

FetchContent_Declare(miniaudio
    URL https://raw.githubusercontent.com/mackron/miniaudio/0.11.26/miniaudio.h
    URL_HASH SHA256=6b376c7fbb1352ba1e0e432ab66069b335ea9405e45cb6c30b97ef0f3c9c3e0e
    DOWNLOAD_NO_EXTRACT ON)
FetchContent_MakeAvailable(miniaudio)
add_library(lucid_audio_device STATIC src/core/audio_device.c)
target_include_directories(lucid_audio_device SYSTEM PUBLIC ${miniaudio_SOURCE_DIR})
if(NOT MSVC)
    target_compile_options(lucid_audio_device PRIVATE -w)
endif()
target_link_libraries(lucid_audio_device PUBLIC $<$<BOOL:${UNIX}>:m> ${CMAKE_DL_LIBS})

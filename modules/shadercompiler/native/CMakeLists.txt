# lucid_shader_<platform>.dll, loaded by lucid from its own folder: the WebAssembly module as machine code, see sandbox.c.
# Needs dist/c of scripts/build.sh, in CI from another job.
cmake_minimum_required(VERSION 3.24)
project(lucid_shader LANGUAGES C)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()
set(LUCID_SHADER_CODE ${CMAKE_CURRENT_SOURCE_DIR}/../dist/c CACHE PATH "The output of wasm2c")

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "lucid is 64-bit only")
elseif(MSVC)
    message(FATAL_ERROR "needs GCC or clang, on Windows MinGW")
elseif(NOT EXISTS ${LUCID_SHADER_CODE}/hlslc.h)
    message(FATAL_ERROR "${LUCID_SHADER_CODE} is empty, run scripts/modules.sh shadercompiler first")
endif()

if(WIN32)
    set(suffix win64)
elseif(APPLE)
    set(suffix osx64)
else()
    set(suffix linux64)
endif()

file(GLOB code CONFIGURE_DEPENDS ${LUCID_SHADER_CODE}/*.c)
add_library(lucid_shader MODULE ${code} sandbox.c)
target_include_directories(lucid_shader PRIVATE ${LUCID_SHADER_CODE} .)
target_compile_definitions(lucid_shader PRIVATE _GNU_SOURCE
    # every access is compared with the size of the memory: guard pages would need signal handlers in the game
    WASM_RT_USE_MMAP=0 WASM_RT_MEMCHECK_BOUNDS_CHECK=1
    # sandbox_enter() does it
    WASM_RT_NONCONFORMING_UNCHECKED_STACK_EXHAUSTION=1)
target_compile_options(lucid_shader PRIVATE -w -fno-strict-aliasing $<$<CONFIG:Release>:-O2>)
set_target_properties(lucid_shader PROPERTIES PREFIX "" OUTPUT_NAME "lucid_shader_${suffix}" SUFFIX ".dll"
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR} C_VISIBILITY_PRESET hidden POSITION_INDEPENDENT_CODE ON SKIP_BUILD_RPATH ON)
if(MINGW)
    target_link_options(lucid_shader PRIVATE -static)
elseif(UNIX AND NOT APPLE)
    target_link_options(lucid_shader PRIVATE -static-libgcc -Wl,-z,defs -Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/exports.map)
    target_link_libraries(lucid_shader PRIVATE m)
endif()

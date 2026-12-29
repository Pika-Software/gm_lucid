cmake_minimum_required(VERSION 3.20)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()

project(gm_lucid LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_C_VISIBILITY_PRESET hidden)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)
set(CMAKE_SKIP_RPATH ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "lucid is 64-bit only")
endif()

if(WIN32)
    set(suffix win64)
elseif(APPLE)
    set(suffix osx64)
else()
    set(suffix linux64)
endif()

option(LUCID_TESTS "Build the tests of the core" ON)
option(LUCID_BENCH "Add `lucid.bench`, experiments that are not part of a release" OFF)

include(FetchContent)
set(LIBUV_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
FetchContent_Declare(libuv
    URL https://github.com/libuv/libuv/archive/refs/tags/v1.53.0.tar.gz
    URL_HASH SHA256=279f3f67a24bb9921fe999ca6cd5e332fade8d515873ef9ba054b70e70a31d9e)
FetchContent_MakeAvailable(libuv)

add_library(lucid_options INTERFACE)
if(MSVC)
    target_compile_options(lucid_options INTERFACE /W4 /utf-8)
else()
    target_compile_options(lucid_options INTERFACE -Wall -Wextra -Wpedantic)
endif()

add_library(lucid_core STATIC src/core/runtime.cpp)
target_link_libraries(lucid_core PUBLIC uv_a PRIVATE lucid_options)

# gmsv_ is the server and the menu, gmcl_ the client. The client is a separate build because it lacks what a server that a
# player joins must not reach.
function(lucid_module target name)
    add_library(${target} MODULE src/module.cpp src/lua/api.cpp $<$<BOOL:${LUCID_BENCH}>:${CMAKE_CURRENT_SOURCE_DIR}/src/bench.cpp>)
    target_link_libraries(${target} PRIVATE lucid_core lucid_options)
    target_compile_definitions(${target} PRIVATE ${ARGN} $<$<BOOL:${LUCID_BENCH}>:LUCID_BENCH>)
    set_target_properties(${target} PROPERTIES PREFIX "" OUTPUT_NAME "${name}_${suffix}" SUFFIX ".dll")
    if(MINGW)
        target_link_options(${target} PRIVATE -static)
    elseif(UNIX AND NOT APPLE)
        # nothing of us may be used by another library of the game or replaced by it
        target_link_options(${target} PRIVATE -static-libstdc++ -static-libgcc -Wl,--exclude-libs,ALL -Wl,-Bsymbolic -Wl,-z,defs)
    endif()
endfunction()

lucid_module(lucid_server gmsv_lucid)
lucid_module(lucid_client gmcl_lucid LUCID_CLIENT)

if(LUCID_TESTS)
    add_executable(core_test tests/core_test.cpp)
    target_link_libraries(core_test PRIVATE lucid_core lucid_options)
    if(MINGW)
        target_link_options(core_test PRIVATE -static)
    endif()
    enable_testing()
    add_test(NAME core COMMAND core_test)
endif()

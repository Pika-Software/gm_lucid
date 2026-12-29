# HLSL to Direct3D 9 bytecode with vkd3d-shader, as a WebAssembly module. Used by scripts/build.sh.
cmake_minimum_required(VERSION 3.24)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()
project(vkd3d_shader LANGUAGES C)

if(NOT EMSCRIPTEN)
    message(FATAL_ERROR "use scripts/build.sh, native/ has the native library")
endif()

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()

find_package(FLEX REQUIRED)
find_package(BISON 3.0 REQUIRED)

include(FetchContent)
# the release has the headers made by widl, the repository of vkd3d does not
FetchContent_Declare(vkd3d
    URL https://dl.winehq.org/vkd3d/source/vkd3d-2.2.tar.xz
    URL_HASH SHA256=6f8cdbfc52e36eb74ab6aff42b1e958c3d9af912ab8f23d16d63711f2bab051b
    # found by shader_test --fuzz
    PATCH_COMMAND patch -p1 -i ${CMAKE_CURRENT_SOURCE_DIR}/patches/hlsl-missing-value.patch)
FetchContent_MakeAvailable(vkd3d)

set(shader ${vkd3d_SOURCE_DIR}/libs/vkd3d-shader)
set(common ${vkd3d_SOURCE_DIR}/libs/vkd3d-common)
set(generated ${CMAKE_CURRENT_BINARY_DIR}/generated)
file(MAKE_DIRECTORY ${generated})
file(WRITE ${generated}/vkd3d_version.h "#define VKD3D_VCS_ID \"\"\n")
flex_target(preproc_lexer ${shader}/preproc.l ${generated}/preproc.yy.c)
flex_target(hlsl_lexer ${shader}/hlsl.l ${generated}/hlsl.yy.c)
bison_target(preproc_parser ${shader}/preproc.y ${generated}/preproc.tab.c)
bison_target(hlsl_parser ${shader}/hlsl.y ${generated}/hlsl.tab.c)
add_flex_bison_dependency(preproc_lexer preproc_parser)
add_flex_bison_dependency(hlsl_lexer hlsl_parser)

set(sources
    # no dxil.c, glsl.c, msl.c, spirv.c and debug.c: src/stubs.c and src/log.c
    ${shader}/checksum.c ${shader}/d3d_asm.c ${shader}/d3dbc.c ${shader}/dxbc.c ${shader}/fx.c ${shader}/hlsl.c
    ${shader}/hlsl_codegen.c ${shader}/hlsl_constant_ops.c ${shader}/ir.c ${shader}/tpf.c ${shader}/vkd3d_shader_main.c
    ${common}/memory.c ${common}/string.c
    ${FLEX_preproc_lexer_OUTPUTS} ${FLEX_hlsl_lexer_OUTPUTS}
    ${BISON_preproc_parser_OUTPUT_SOURCE} ${BISON_hlsl_parser_OUTPUT_SOURCE}
    src/log.c src/stubs.c src/vkw.c)

add_executable(vkd3d-shader ${sources})
set_target_properties(vkd3d-shader PROPERTIES SUFFIX .wasm)
target_include_directories(vkd3d-shader PRIVATE ${generated} src ${vkd3d_SOURCE_DIR}/include ${vkd3d_SOURCE_DIR}/include/private
    ${shader} ${vkd3d_SOURCE_DIR})
target_compile_definitions(vkd3d-shader PRIVATE _GNU_SOURCE LIBVKD3D_SHADER_SOURCE)
# GMod's Chromium is 86: no SIMD, reference types or exceptions. Imports are WASI and one no-op.
set(features -O2 -mcpu=mvp -msign-ext -mnontrapping-fptoint -mbulk-memory -mmutable-globals)
target_compile_options(vkd3d-shader PRIVATE -w ${features})
target_link_options(vkd3d-shader PRIVATE ${features}
    --no-entry -sSTANDALONE_WASM -sALLOW_MEMORY_GROWTH -sINITIAL_MEMORY=33554432 -sSTACK_SIZE=1048576 -sMIN_CHROME_VERSION=86
    -sEXPORTED_FUNCTIONS=_vkw_alloc,_vkw_free,_vkw_clear_files,_vkw_set_file,_vkw_compile,_vkw_job,_vkw_set_raw,_vkw_out,_vkw_out_size,_vkw_msgs,_vkw_msgs_size)

#!/usr/bin/env bash
# Builds dist/vkd3d-shader.wasm, and dist/c for the native library in native/.
# Needs emscripten, cmake, ninja, flex, bison and wabt ( `nix develop .#wasm` ).
set -euo pipefail
cd "$(dirname "$0")/.."
export EM_CACHE="${EM_CACHE:-$PWD/build/emcache}"
mkdir -p dist
emcmake cmake -S . -B build/wasm -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/wasm
cp build/wasm/vkd3d-shader.wasm dist/

rm -rf build/c && mkdir -p build/c
( cd build/c && wasm2c ../wasm/vkd3d-shader.wasm --module-name=hlslc --num-outputs=16 -o hlslc.c )
# every function starts with our check of the stack and the time
grep -q '^#define FUNC_PROLOGUE$' build/c/hlslc-impl.h
sed -i 's/^#define FUNC_PROLOGUE$/#include "sandbox.h"\n#define FUNC_PROLOGUE sandbox_enter();/' build/c/hlslc-impl.h
include=$(dirname "$(dirname "$(command -v wasm2c)")")/include
cp "$include"/wasm-rt*.h build/c/
rm -rf dist/c && mv build/c dist/c
ls -l dist/vkd3d-shader.wasm

#!/usr/bin/env sh
# Builds dist/texconv.wasm for Chromium 86 in the shell of `nix develop .#wasm`.
set -eu

cd "$(dirname "$0")/.."
export EM_CACHE="${EM_CACHE:-$PWD/build/emcache}"
mkdir -p dist

# the first time takes minutes: emscripten builds its libraries and liblzma tries out the compiler
[ -f build/wasm/build.ninja ] || emcmake cmake -S . -B build/wasm -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/wasm --target texconv
cp build/wasm/texconv.wasm dist/

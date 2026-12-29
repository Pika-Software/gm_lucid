#!/usr/bin/env sh
set -eu

cd "$(dirname "$0")/.."
export EM_CACHE="${EM_CACHE:-$PWD/build/emcache}"
mkdir -p dist

# the first time takes minutes: emscripten builds its libraries and liblzma tries out the compiler
[ -f build/wasm/build.ninja ] || emcmake cmake -S . -B build/wasm -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/wasm --target compress
cp build/wasm/compress.wasm dist/

# gm_wasm's patched wamrc ( `nix build ~/Projects/gm_wasm#wamrc` ) also builds compress.aot ( x86_64 ) for the server,
# stock wamrc output ignores gm_wasm deadlines and `close`
if [ -n "${WAMRC:-}" ]; then
    "$WAMRC" --target=x86_64 --opt-level=3 --bounds-checks=1 --stack-bounds-checks=1 --enable-multi-thread \
        -o dist/compress.aot dist/compress.wasm
fi

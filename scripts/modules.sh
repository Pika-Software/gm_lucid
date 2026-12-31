#!/usr/bin/env bash
# Builds and tests the WebAssembly modules, at the same time. The results are in dist/, logs in build/modules/.
# Usage: scripts/modules.sh [audio compress crypto image lightcompiler procedural shadercompiler steamaudio]
set -euo pipefail
cd "$(dirname "$0")/.."

[ $# -gt 0 ] || set -- audio compress crypto image lightcompiler procedural shadercompiler steamaudio
mkdir -p dist build/modules

shell() { # name, command
    if [ "$1" = steamaudio ]; then
        nix develop .#steamaudio -c bash -euo pipefail -c "$2"
    else
        nix develop .#wasm -c bash -euo pipefail -c "$2"
    fi
}

module() {
    case $1 in
    audio) shell "$1" "npm test && cp dist/audio.{wasm,aot} ../../dist/" ;;
    compress) shell "$1" "npm test && cp dist/compress.{wasm,aot} ../../dist/" ;;
    crypto) shell "$1" "npm test && cp dist/crypto.{wasm,aot} ../../dist/" ;;
    image) shell "$1" "npm test && cp dist/image.wasm ../../dist/" ;;
    lightcompiler) shell "$1" "npm test && cp dist/lightcompiler.{wasm,aot} ../../dist/" ;;
    procedural) shell "$1" "npm test && cp dist/procedural.{wasm,aot} ../../dist/" ;;
    shadercompiler) shell "$1" "scripts/build.sh && node test/job.mjs && cp dist/vkd3d-shader.wasm ../../dist/" ;;
    steamaudio) shell "$1" "scripts/setup.sh && scripts/build-all.sh && node test/smoke.mjs \
        && scripts/build-gmod.sh && node test/smoke-gmod.mjs \
        && scripts/build-gmod.sh native && node test/smoke-gmod.mjs dist/native/steam_audio_native.wasm \
        && cp dist/gmod/steam_audio_gmod.{wasm,aot} dist/native/steam_audio_native.wasm dist/steam_audio.{js,wasm} ../../dist/" ;;
    *) echo "unknown module $1" >&2; return 1 ;;
    esac
}

declare -A jobs
for name in "$@"; do
    ( cd "modules/$name" && module "$name" ) > "build/modules/$name.log" 2>&1 &
    jobs[$name]=$!
done
failed=0
for name in "$@"; do
    if wait "${jobs[$name]}"; then
        echo "$name: ok"
    else
        echo "$name: FAILED, the end of build/modules/$name.log:"
        tail -n "${LINES_ON_FAILURE:-40}" "build/modules/$name.log"
        failed=1
    fi
done
exit $failed

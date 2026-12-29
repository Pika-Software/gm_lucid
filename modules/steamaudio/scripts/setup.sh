#!/usr/bin/env bash
# Writable copy of the Steam Audio source that flake.lock pins, with patches/ applied. Its build writes into the source tree.
set -euo pipefail
cd "$(dirname "$0")/.."
: "${STEAM_AUDIO_SOURCE:?is set by nix develop .#steamaudio}"
VENDOR=$PWD/vendor/steam-audio
STAMP=$VENDOR/.flake-source

if [[ ! -f "$VENDOR/core/CMakeLists.txt" ]]; then
    mkdir -p "$VENDOR"
    cp -R "$STEAM_AUDIO_SOURCE/." "$VENDOR/"
    chmod -R u+w "$VENDOR"
    echo "$STEAM_AUDIO_SOURCE" > "$STAMP"
elif [[ "$(cat "$STAMP" 2>/dev/null)" != "$STEAM_AUDIO_SOURCE" ]]; then
    echo "error: $VENDOR is from another source than flake.lock has, remove it to get the new one" >&2
    exit 1
fi
scripts/apply-patches.sh

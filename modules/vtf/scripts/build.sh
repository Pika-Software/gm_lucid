#!/usr/bin/env bash
# Builds dist/texconv.wasm for Chromium 86. Run inside `nix develop`.
set -euo pipefail
cd "$(dirname "$0")/.."
cargo build --release --target wasm32-unknown-unknown
mkdir -p dist
wasm-opt -O3 --mvp-features --enable-sign-ext --enable-nontrapping-float-to-int --enable-bulk-memory --enable-mutable-globals \
  target/wasm32-unknown-unknown/release/texconv.wasm -o dist/texconv.wasm

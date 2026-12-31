#!/usr/bin/env sh
# Runs the tests of modules/image with the native code. Usage: tests/image.sh <image_test>, needs Node.js and ImageMagick.
set -eu

IMAGE_TEST="$(realpath "$1")"
export IMAGE_TEST
cd "$(dirname "$0")/../modules/image"
exec node --import ../../tests/image_native.mjs --test "tests/*.test.js"

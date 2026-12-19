#!/usr/bin/env bash
# Configure and build Mother1NESRecomp (cycle backend) on Linux or macOS.
# Usage: ./build_linux.sh /path/to/EarthBound.nes [build-dir]
set -euo pipefail

if [ $# -lt 1 ]; then
    echo "Usage: $0 /path/to/Earth_Bound_USA.nes [build-dir]" >&2
    exit 2
fi

ROM_PATH="$(realpath "$1")"
BUILD_DIR="${2:-build-release}"

if [ ! -f "$ROM_PATH" ]; then
    echo "ROM not found: $ROM_PATH" >&2
    exit 1
fi

cmake -S . -B "$BUILD_DIR" \
    -DCMAKE_BUILD_TYPE=Release \
    -DNESRECOMP_BACKEND=cycle \
    -DNESRECOMP_ROM="$ROM_PATH"

cmake --build "$BUILD_DIR" --config Release --parallel

echo "Built: $BUILD_DIR/Mother1NESRecomp"

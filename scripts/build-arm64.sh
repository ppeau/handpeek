#!/usr/bin/env bash
# Cross-compile handpeek for the Steam Frame (Linux ARM64) and package it.
# Runs on x86_64 Linux: GitHub Actions or WSL Ubuntu.
# One-time setup: sudo apt install -y cmake ninja-build g++-aarch64-linux-gnu
# Output: dist/handpeek-linux-arm64.tar.gz
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD="$ROOT/build/linux-arm64"
STAGE="$BUILD/stage/handpeek"
DIST="$ROOT/dist"

for tool in cmake ninja aarch64-linux-gnu-g++; do
  command -v "$tool" >/dev/null || {
    echo "missing $tool - run: sudo apt install -y cmake ninja-build g++-aarch64-linux-gnu" >&2
    exit 1
  }
done

cmake -S "$ROOT" -B "$BUILD" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE="$ROOT/cmake/toolchain-aarch64-linux.cmake"
cmake --build "$BUILD"

rm -rf "$STAGE"
cmake --install "$BUILD" --prefix "$STAGE"
git -C "$ROOT" describe --tags --always --dirty 2>/dev/null > "$STAGE/VERSION" || echo dev > "$STAGE/VERSION"

mkdir -p "$DIST"
tar -C "$BUILD/stage" -czf "$DIST/handpeek-linux-arm64.tar.gz" handpeek
echo "built $DIST/handpeek-linux-arm64.tar.gz ($(cat "$STAGE/VERSION"))"

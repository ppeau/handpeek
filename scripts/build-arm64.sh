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

# The hand tracker, built from its source in third_party/umeframe, with its libraries, models and settings:
#   bin/handpeek-tracker, lib/libhandpeek_camtap.so (loaded into SteamVR's camera service: hands it the camera
#   frames), lib/tracker/ (ONNX Runtime), share/handpeek/tracker/{tracker.conf, models/{mediapipe,umetrack}}
command -v patchelf >/dev/null || { echo "missing patchelf - run: sudo apt install -y patchelf" >&2; exit 1; }
bash "$ROOT/scripts/build-umeframe-arm64.sh" >/dev/null
UB="$ROOT/build/umeframe-arm64"
UME="$ROOT/third_party/umeframe"
TR="$STAGE/share/handpeek/tracker"
mkdir -p "$STAGE/bin" "$STAGE/lib/tracker" "$TR/models/mediapipe" "$TR/models/umetrack"
install -m 755 "$UB/build/fht-trackerd" "$STAGE/bin/handpeek-tracker"
patchelf --set-rpath '$ORIGIN/../lib/tracker' "$STAGE/bin/handpeek-tracker"
install -m 755 "$UB/build/libfht_camtap.so" "$STAGE/lib/libhandpeek_camtap.so"
cp -P "$UB/deps/onnxruntime/lib/"libonnxruntime.so* "$STAGE/lib/tracker/"
cp "$UME"/third_party/mediapipe/*.ncnn.param "$UME"/third_party/mediapipe/*.ncnn.bin "$UME"/third_party/mediapipe/*.onnx \
   "$UME/third_party/mediapipe/LICENSE" "$TR/models/mediapipe/"
cp "$ROOT"/assets/tracker/models/umetrack/* "$TR/models/umetrack/"
cp "$ROOT/assets/tracker/tracker.conf" "$TR/tracker.conf"
cp "$UB/deps/onnxruntime/LICENSE" "$STAGE/share/doc/handpeek/LICENSE.onnxruntime"
cp "$UB/deps/onnxruntime/ThirdPartyNotices.txt" "$STAGE/share/doc/handpeek/ThirdPartyNotices.onnxruntime.txt"
cp "$UB/deps/ncnn/LICENSE.txt" "$STAGE/share/doc/handpeek/LICENSE.ncnn"

mkdir -p "$DIST"
tar -C "$BUILD/stage" -czf "$DIST/handpeek-linux-arm64.tar.gz" handpeek
echo "built $DIST/handpeek-linux-arm64.tar.gz ($(cat "$STAGE/VERSION"))"

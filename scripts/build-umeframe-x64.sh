#!/usr/bin/env bash
# Builds UmeFrame's tracking backends for this PC (x86-64 Linux, WSL) with the replay tool ume_replay (tools/ume-replay),
# to tune the hand search on Frame recordings. Same dependencies as build-umeframe-arm64.sh, x86-64 builds.
# Output: $HP_X64_OUT (default ~/handpeek-tools/umeframe-x64)/build/ume_replay
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
UME="$ROOT/third_party/umeframe"
OUT="${HP_X64_OUT:-$HOME/handpeek-tools/umeframe-x64}"
DEPS="$OUT/deps"
ORT_VERSION=1.23.1
NCNN_VERSION=20261020
NCNN_SHA256=699d9acc67489eee0993a551ca1ebc247bbf0f4e33babe1dec810e6a9a52b988
mkdir -p "$DEPS"

# ONNX Runtime (x86-64 prebuilt)
if [ "$(cat "$DEPS/onnxruntime/VERSION" 2>/dev/null)" != "$ORT_VERSION" ]; then
  tgz="onnxruntime-linux-x64-$ORT_VERSION"
  curl -fsSL -o "$DEPS/ort.tgz" "https://github.com/microsoft/onnxruntime/releases/download/v$ORT_VERSION/$tgz.tgz"
  rm -rf "$DEPS/onnxruntime" "$DEPS/$tgz"
  tar -C "$DEPS" -xzf "$DEPS/ort.tgz"
  mv "$DEPS/$tgz" "$DEPS/onnxruntime"
  echo "$ORT_VERSION" > "$DEPS/onnxruntime/VERSION"
  rm -f "$DEPS/ort.tgz"
fi

# ncnn (static, CPU), 
if [ "$(cat "$DEPS/ncnn/VERSION" 2>/dev/null)" != "$NCNN_VERSION" ]; then
  tmp="$OUT/ncnn-src"
  rm -rf "$tmp" && mkdir -p "$tmp"
  curl -fsSL -o "$tmp/ncnn.zip" "https://github.com/Tencent/ncnn/releases/download/$NCNN_VERSION/ncnn-$NCNN_VERSION-full-source.zip"
  echo "$NCNN_SHA256  $tmp/ncnn.zip" | sha256sum -c --quiet
  python3 -m zipfile -e "$tmp/ncnn.zip" "$tmp/src"
  cmake -S "$tmp/src" -B "$tmp/build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$DEPS/ncnn" -DCMAKE_INSTALL_LIBDIR=lib \
    -DNCNN_VULKAN=OFF -DNCNN_OPENMP=OFF -DNCNN_SHARED_LIB=OFF -DNCNN_BUILD_TOOLS=ON -DNCNN_SIMPLEOCV=ON \
    -DNCNN_BUILD_EXAMPLES=OFF -DNCNN_BUILD_BENCHMARK=OFF -DNCNN_BUILD_TESTS=OFF > "$tmp/cmake.log" 2>&1 ||
    { tail -20 "$tmp/cmake.log" >&2; exit 1; }
  cmake --build "$tmp/build" --target ncnn > "$tmp/build.log" 2>&1 ||
    { grep -E "error" "$tmp/build.log" | head -20 >&2; exit 1; }
  rm -rf "$DEPS/ncnn"
  cmake --install "$tmp/build/src" > /dev/null
  cp "$tmp/src/LICENSE.txt" "$DEPS/ncnn/LICENSE.txt"
  echo "$NCNN_VERSION" > "$DEPS/ncnn/VERSION"
  rm -rf "$tmp"
fi

# UmeFrame's daemon and camtap shim
cmake -S "$ROOT/tools/ume-replay" -B "$OUT/build" -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DFHT_ONNXRUNTIME_DIR="$DEPS/onnxruntime" -DFHT_NCNN_DIR="$DEPS/ncnn" > "$OUT/cmake.log" 2>&1 ||
  { tail -30 "$OUT/cmake.log" >&2; exit 1; }
grep -E "model backends" "$OUT/cmake.log" || true
cmake --build "$OUT/build" --target ume_replay > "$OUT/build.log" 2>&1 ||
  { grep -E "error|Error" "$OUT/build.log" | head -30 >&2; exit 1; }
ls -la "$OUT/build/ume_replay"

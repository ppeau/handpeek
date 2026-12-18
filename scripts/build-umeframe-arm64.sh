#!/usr/bin/env bash
# Cross-compiles UmeFrame's hand tracking daemon (third_party/umeframe: fht-trackerd, the camtap shim) for the
# Steam Frame, with the dependencies UmeFrame's own installer uses: ONNX Runtime 1.23.1 (Microsoft's aarch64 build)
# and ncnn 20261020 (built from source, as installer/build_ncnn.sh does).
# Output: build/umeframe-arm64/stage (bin/, lib/, onnxruntime/, ncnn/)
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
UME="$ROOT/third_party/umeframe"
OUT="$ROOT/build/umeframe-arm64"
DEPS="$OUT/deps"
TC="$ROOT/cmake/toolchain-aarch64-linux.cmake"
ORT_VERSION=1.23.1
NCNN_VERSION=20261020
NCNN_SHA256=699d9acc67489eee0993a551ca1ebc247bbf0f4e33babe1dec810e6a9a52b988
mkdir -p "$DEPS"

# ONNX Runtime (aarch64 prebuilt)
if [ "$(cat "$DEPS/onnxruntime/VERSION" 2>/dev/null)" != "$ORT_VERSION" ]; then
  tgz="onnxruntime-linux-aarch64-$ORT_VERSION"
  curl -fsSL -o "$DEPS/ort.tgz" "https://github.com/microsoft/onnxruntime/releases/download/v$ORT_VERSION/$tgz.tgz"
  rm -rf "$DEPS/onnxruntime" "$DEPS/$tgz"
  tar -C "$DEPS" -xzf "$DEPS/ort.tgz"
  mv "$DEPS/$tgz" "$DEPS/onnxruntime"
  echo "$ORT_VERSION" > "$DEPS/onnxruntime/VERSION"
  rm -f "$DEPS/ort.tgz"
fi

# ncnn (static, CPU), plus ncnn2int8 for the Frame
if [ "$(cat "$DEPS/ncnn/VERSION" 2>/dev/null)" != "$NCNN_VERSION" ]; then
  tmp="$OUT/ncnn-src"
  rm -rf "$tmp" && mkdir -p "$tmp"
  curl -fsSL -o "$tmp/ncnn.zip" "https://github.com/Tencent/ncnn/releases/download/$NCNN_VERSION/ncnn-$NCNN_VERSION-full-source.zip"
  echo "$NCNN_SHA256  $tmp/ncnn.zip" | sha256sum -c --quiet
  python3 -m zipfile -e "$tmp/ncnn.zip" "$tmp/src"
  cmake -S "$tmp/src" -B "$tmp/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE="$TC" \
    -DCMAKE_INSTALL_PREFIX="$DEPS/ncnn" -DCMAKE_INSTALL_LIBDIR=lib \
    -DNCNN_VULKAN=OFF -DNCNN_OPENMP=OFF -DNCNN_SHARED_LIB=OFF -DNCNN_BUILD_TOOLS=ON -DNCNN_SIMPLEOCV=ON \
    -DNCNN_BUILD_EXAMPLES=OFF -DNCNN_BUILD_BENCHMARK=OFF -DNCNN_BUILD_TESTS=OFF > "$tmp/cmake.log" 2>&1 ||
    { tail -20 "$tmp/cmake.log" >&2; exit 1; }
  cmake --build "$tmp/build" --target ncnn ncnn2int8 > "$tmp/build.log" 2>&1 ||
    { grep -E "error" "$tmp/build.log" | head -20 >&2; exit 1; }
  rm -rf "$DEPS/ncnn"
  cmake --install "$tmp/build/src" > /dev/null
  install -D -m 755 "$tmp/build/tools/quantize/ncnn2int8" "$DEPS/ncnn/bin/ncnn2int8"
  cp "$tmp/src/LICENSE.txt" "$DEPS/ncnn/LICENSE.txt"
  echo "$NCNN_VERSION" > "$DEPS/ncnn/VERSION"
  rm -rf "$tmp"
fi

# UmeFrame's daemon and camtap shim
cmake -S "$UME" -B "$OUT/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE="$TC" \
  -DFHT_ONNXRUNTIME_DIR="$DEPS/onnxruntime" -DFHT_NCNN_DIR="$DEPS/ncnn" > "$OUT/cmake.log" 2>&1 ||
  { tail -30 "$OUT/cmake.log" >&2; exit 1; }
grep -E "model backends" "$OUT/cmake.log" || true
cmake --build "$OUT/build" --target fht-trackerd fht_camtap > "$OUT/build.log" 2>&1 ||
  { grep -E "error|Error" "$OUT/build.log" | head -30 >&2; exit 1; }
ls -la "$OUT/build/fht-trackerd" "$OUT/build/libfht_camtap.so"

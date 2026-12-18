#!/usr/bin/env bash
# build_ncnn.sh <install folder> - builds ncnn (Tencent, BSD-3-Clause), which runs the hand tracking network's image
# backbone (umetrack_backbone): the pinned release's source, checked against its sha256, built CPU-only (no Vulkan,
# no OpenMP) as a static library, plus its ncnn2int8 tool. Installs lib/, include/, bin/ncnn2int8, LICENSE.txt and
# VERSION into the folder; nothing outside it. Does nothing if that version is already there.
# Used by frame_install.sh (source installs, on the Frame) and the release workflow (the Frame bundle).
set -euo pipefail
NCNN_VERSION=20261020
NCNN_SHA256=699d9acc67489eee0993a551ca1ebc247bbf0f4e33babe1dec810e6a9a52b988  # ncnn-$NCNN_VERSION-full-source.zip
PREFIX=${1:?usage: build_ncnn.sh <install folder>}

if [ "$(cat "$PREFIX/VERSION" 2>/dev/null)" = "$NCNN_VERSION" ] && [ -f "$PREFIX/lib/libncnn.a" ] && [ -x "$PREFIX/bin/ncnn2int8" ]; then
    exit 0
fi
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
curl -fsSL -o "$tmp/ncnn.zip" "https://github.com/Tencent/ncnn/releases/download/$NCNN_VERSION/ncnn-$NCNN_VERSION-full-source.zip"
echo "$NCNN_SHA256  $tmp/ncnn.zip" | sha256sum -c --quiet
python3 -m zipfile -e "$tmp/ncnn.zip" "$tmp/src"
cmake -S "$tmp/src" -B "$tmp/build" -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$PREFIX" -DCMAKE_INSTALL_LIBDIR=lib \
    -DNCNN_VULKAN=OFF -DNCNN_OPENMP=OFF -DNCNN_SHARED_LIB=OFF -DNCNN_BUILD_TOOLS=ON \
    -DNCNN_BUILD_EXAMPLES=OFF -DNCNN_BUILD_BENCHMARK=OFF -DNCNN_BUILD_TESTS=OFF > "$tmp/cmake.log" 2>&1 ||
    { tail -20 "$tmp/cmake.log" >&2; exit 1; }
cmake --build "$tmp/build" -j"$(nproc)" --target ncnn ncnn2int8 > "$tmp/build.log" 2>&1 ||
    { grep -E "error" "$tmp/build.log" | head -20 >&2; exit 1; }
rm -rf "$PREFIX"
cmake --install "$tmp/build/src" > /dev/null
install -D -m 755 "$tmp/build/tools/quantize/ncnn2int8" "$PREFIX/bin/ncnn2int8"
cp "$tmp/src/LICENSE.txt" "$PREFIX/LICENSE.txt"
echo "$NCNN_VERSION" > "$PREFIX/VERSION"

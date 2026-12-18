#!/usr/bin/env bash
# Stages UmeFrame's tracker for the Frame in its own install layout (~/.local/share/frame-hand-tracking):
# bin/fht-trackerd, lib/libfht_camtap.so, onnxruntime/lib, ncnn/bin/ncnn2int8, models/{mediapipe,umetrack},
# config/handtracking.example.conf, systemd unit. UmeTrack models from $UMETRACK_STAGE (built on this PC).
# Output: build/umeframe-arm64/frame-hand-tracking.tar.gz
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
UME="$ROOT/third_party/umeframe"
OUT="$ROOT/build/umeframe-arm64"
UMETRACK_STAGE="${UMETRACK_STAGE:-$HOME/handpeek-tools/umetrack/stage}"
S="$OUT/stage/frame-hand-tracking"
command -v patchelf >/dev/null || { echo "missing patchelf: sudo apt install -y patchelf" >&2; exit 1; }
rm -rf "$OUT/stage" && mkdir -p "$S"/{bin,lib,models/mediapipe,models/umetrack,config,systemd,onnxruntime,ncnn/bin}
cp "$OUT/build/fht-trackerd" "$S/bin/"
patchelf --set-rpath '$ORIGIN:$ORIGIN/../onnxruntime/lib' "$S/bin/fht-trackerd"
cp "$OUT/build/libfht_camtap.so" "$S/lib/"
cp -P "$OUT/deps/onnxruntime/lib/"libonnxruntime.so* "$S/onnxruntime/" 2>/dev/null || true
mkdir -p "$S/onnxruntime/lib" && cp -P "$OUT/deps/onnxruntime/lib/"libonnxruntime.so* "$S/onnxruntime/lib/" && rm -f "$S"/onnxruntime/libonnxruntime*
cp "$OUT/deps/onnxruntime/LICENSE" "$S/onnxruntime/" 2>/dev/null || true
cp "$OUT/deps/ncnn/bin/ncnn2int8" "$S/ncnn/bin/"
cp "$UME"/third_party/mediapipe/*.onnx "$UME"/third_party/mediapipe/*.ncnn.param "$UME"/third_party/mediapipe/*.ncnn.bin \
   "$UME/third_party/mediapipe/LICENSE" "$S/models/mediapipe/"
cp "$UMETRACK_STAGE"/* "$S/models/umetrack/"
cp "$UME/config/handtracking.example.conf" "$S/config/"
cp "$UME/installer/systemd/fht-trackerd.service" "$S/systemd/"
tar -C "$OUT/stage" -czf "$OUT/frame-hand-tracking.tar.gz" frame-hand-tracking
ls -la "$OUT/frame-hand-tracking.tar.gz"

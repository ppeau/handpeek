#!/usr/bin/env bash
# Rebuilds third_party/mediapipe/*.onnx from Google's hand_landmarker.task. Run on a PC (needs ~1 GB of Python
# packages): pip install tensorflow-cpu tf2onnx
set -euo pipefail
OUT=$(cd "$(dirname "$0")/../third_party/mediapipe" && pwd)
TMP=$(mktemp -d)
curl -fsSL -o "$TMP/hand_landmarker.task" \
  https://storage.googleapis.com/mediapipe-models/hand_landmarker/hand_landmarker/float16/latest/hand_landmarker.task
python3 -m zipfile -e "$TMP/hand_landmarker.task" "$TMP"
for m in hand_detector hand_landmarks_detector; do
  python3 -m tf2onnx.convert --tflite "$TMP/$m.tflite" --output "$OUT/$m.onnx" --opset 17
done
sha256sum "$OUT"/*.onnx

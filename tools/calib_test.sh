#!/usr/bin/env bash
# Builds and runs tools/calib_test.cpp on a PC (Linux or WSL). Needs engine/scripts/build-opencv.sh x64 once.
# The pictures land in build/ui (raw RGBA: two 32-bit sizes, then the pixels).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"; OUT="$ROOT/build/ui"; mkdir -p "$OUT"
CV="$ROOT/engine/build/opencv-x64"
g++ -std=c++17 -O2 '-DPEEK_APP="handpeek"' -I"$ROOT/src" -I"$ROOT/engine/src" -I"$ROOT/engine/third_party/stb" \
  -isystem "$CV/include/opencv4" "$ROOT/tools/calib_test.cpp" "$ROOT/engine/src/ui/ui_paint.cpp" "$ROOT/engine/src/room/room_finder.cpp" \
  -L"$CV/lib" -L"$CV/lib/opencv4/3rdparty" -lopencv_calib3d -lopencv_features2d -lopencv_flann -lopencv_imgproc -lopencv_core \
  $(ls "$CV"/lib/opencv4/3rdparty/*.a) -lpthread -ldl -o "$OUT/calib_test"
PEEK_FONTS="$ROOT/engine/assets/fonts" "$OUT/calib_test" "$OUT"

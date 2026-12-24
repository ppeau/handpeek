#!/usr/bin/env bash
# docs/panel.png, drawn on a PC (Linux / WSL; needs python3 with Pillow): tools/render_panel.sh VERSION
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"; T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
g++ -std=c++17 -O2 '-DPEEK_APP="handpeek"' -I"$ROOT/src" -I"$ROOT/engine/src" -I"$ROOT/engine/third_party/stb" \
  "$ROOT/tools/render_panel.cpp" "$ROOT/engine/src/ui/ui_paint.cpp" -o "$T/r"
read -r W H < <(PEEK_FONTS="$ROOT/engine/assets/fonts" "$T/r" "$T/p" "${1:?version}")
python3 -c "import sys; from PIL import Image; Image.frombytes('RGBA', ($W, $H), open(sys.argv[1], 'rb').read()).convert('RGB').save(sys.argv[2], optimize=True)" "$T/p" "$ROOT/docs/panel.png"

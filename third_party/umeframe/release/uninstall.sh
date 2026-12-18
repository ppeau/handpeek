#!/usr/bin/env bash
# UmeFrame uninstaller (Linux PC). Run in a terminal: ./uninstall.sh   Asks whether to remove UmeFrame from the Frame,
# this PC or both, and whether to keep your settings. Same as "./install.sh --uninstall" (options: --pc-only,
# --frame-only, --purge, --target steamos@<frame address>, --yes).
DIR=$(cd "$(dirname "$0")" && pwd)
exec "$DIR/bin/uv" run --no-project --python 3.12 --quiet "$DIR/app/fht_install.py" --uninstall "$@"

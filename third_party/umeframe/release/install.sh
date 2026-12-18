#!/usr/bin/env bash
# UmeFrame installer (Linux PC). Run in a terminal: ./install.sh   (options: ./install.sh --help)
# Uses the bundled uv to run the installer with Python 3.12 (downloaded by uv the first time; nothing to install).
DIR=$(cd "$(dirname "$0")" && pwd)
exec "$DIR/bin/uv" run --no-project --python 3.12 --quiet "$DIR/app/fht_install.py" "$@"

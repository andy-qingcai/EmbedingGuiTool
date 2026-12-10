#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
QT_PREFIX=${QT_PREFIX:-/opt/homebrew/opt/qtbase}
python3 "$ROOT/scripts/check_layers.py"
cmake -S "$ROOT" -B "$ROOT/build" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_PREFIX_PATH="$QT_PREFIX;/opt/homebrew/opt/qtserialport" \
  -DQt6SerialPort_DIR=/opt/homebrew/opt/qtserialport/lib/cmake/Qt6SerialPort
cmake --build "$ROOT/build" --parallel
ctest --test-dir "$ROOT/build" --output-on-failure

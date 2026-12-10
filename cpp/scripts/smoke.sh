#!/bin/sh
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
if [ ! -x "$ROOT/build/egt_cpp" ]; then
  echo "build first: ./cpp/scripts/build.sh" >&2
  exit 2
fi
WORK=$(mktemp -d "${TMPDIR:-/tmp}/egt-cpp-smoke.XXXXXX")
trap 'rm -rf "$WORK"' EXIT
QT_QPA_PLATFORM=offscreen "$ROOT/build/egt_cpp" --demo --exit-after-ms 1500 --workspace "$WORK"
QT_QPA_PLATFORM=offscreen "$ROOT/build/egt_bench"

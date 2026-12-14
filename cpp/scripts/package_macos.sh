#!/bin/sh
# Build a self-contained macOS .app bundle and a zip. Requires macdeployqt from
# the same Qt installation used for the build. Set SKIP_BUILD=1 when the caller
# already built and tested the tree (CI does this).
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
QT_PREFIX=${QT_PREFIX:-${QT_ROOT_DIR:-/opt/homebrew/opt/qtbase}}
DIST=${DIST:-"$ROOT/dist"}
ARCH=$(uname -m)
APP="$DIST/EGT-CPP.app"

if [ "${SKIP_BUILD:-0}" != "1" ]; then
    "$ROOT/scripts/build.sh"
fi

rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"
cp "$ROOT/build/egt_cpp" "$APP/Contents/MacOS/EGT-CPP"
cat > "$APP/Contents/Info.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleExecutable</key><string>EGT-CPP</string>
  <key>CFBundleIdentifier</key><string>local.egt.cpp</string>
  <key>CFBundleName</key><string>EGT-CPP</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleShortVersionString</key><string>0.1.0</string>
  <key>CFBundleVersion</key><string>0.1.0</string>
  <key>NSHighResolutionCapable</key><true/>
</dict>
</plist>
PLIST

"$QT_PREFIX/bin/macdeployqt" "$APP" -always-overwrite
ZIP="$DIST/EGT-CPP-macOS-$ARCH.zip"
rm -f "$ZIP"
ditto -c -k --sequesterRsrc --keepParent "$APP" "$ZIP"
echo "created $ZIP"

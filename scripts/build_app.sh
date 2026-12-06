#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="$ROOT/build"
APP="$BUILD/CN-WoW Patcher.app"
APP_VER="${APP_VER:-1.12.4}"

mkdir -p "$BUILD"

echo "[1/5] Compiling cnwow-probe & cnwow-helper (arm64 C)..."
clang -arch arm64 -O2 -Wall -Wextra -Werror \
    "$ROOT/core/mach_patcher.c" "$ROOT/cli/cnwow_probe.c" \
    -o "$BUILD/cnwow-probe"

clang -arch arm64 -O2 -Wall -Wextra -Werror -pthread \
    "$ROOT/core/mach_patcher.c" "$ROOT/helper/cnwow_helper.c" \
    -o "$BUILD/cnwow-helper"

echo "[2/5] Compiling CN-WoW Patcher GUI (arm64 Swift/AppKit)..."
swiftc -O -swift-version 5 -target arm64-apple-macosx14.0 \
    -framework Cocoa \
    "$ROOT/app/main.swift" \
    -o "$BUILD/cnwow-gui"

echo "[3/5] Generating AppIcon.icns..."
ICON_PNG="$BUILD/logo_1024.png"
if [ -f "$ROOT/assets/icon_1024.png" ]; then
    cp "$ROOT/assets/icon_1024.png" "$ICON_PNG"
else
    swift "$ROOT/scripts/make_icon.swift" "$ICON_PNG"
fi

ICONSET="$BUILD/AppIcon.iconset"
rm -rf "$ICONSET"
mkdir -p "$ICONSET"
for sz in 16 32 128 256 512; do
    sips -z "$sz" "$sz" "$ICON_PNG" --out "$ICONSET/icon_${sz}x${sz}.png" >/dev/null
    sz2=$((sz * 2))
    sips -z "$sz2" "$sz2" "$ICON_PNG" --out "$ICONSET/icon_${sz}x${sz}@2x.png" >/dev/null
done
iconutil -c icns "$ICONSET" -o "$BUILD/AppIcon.icns"

echo "[4/5] Assembling CN-WoW Patcher.app bundle..."
rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Helpers" "$APP/Contents/Resources"

cp "$BUILD/cnwow-gui"    "$APP/Contents/MacOS/CN-WoW Patcher"
cp "$BUILD/cnwow-helper" "$APP/Contents/Helpers/cnwow-helper"
cp "$BUILD/AppIcon.icns" "$APP/Contents/Resources/AppIcon.icns"
chmod 755 "$APP/Contents/MacOS/CN-WoW Patcher" "$APP/Contents/Helpers/cnwow-helper"
printf 'APPL????' > "$APP/Contents/PkgInfo"

cat > "$APP/Contents/Info.plist" << EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>CFBundleDevelopmentRegion</key>
    <string>zh_CN</string>
    <key>CFBundleDisplayName</key>
    <string>CN-WoW Patcher</string>
    <key>CFBundleExecutable</key>
    <string>CN-WoW Patcher</string>
    <key>CFBundleIconFile</key>
    <string>AppIcon</string>
    <key>CFBundleIdentifier</key>
    <string>com.cnwow.patcher.mac</string>
    <key>CFBundleInfoDictionaryVersion</key>
    <string>6.0</string>
    <key>CFBundleName</key>
    <string>CN-WoW Patcher</string>
    <key>CFBundlePackageType</key>
    <string>APPL</string>
    <key>CFBundleShortVersionString</key>
    <string>${APP_VER}</string>
    <key>CFBundleVersion</key>
    <string>1124</string>
    <key>LSMinimumSystemVersion</key>
    <string>14.0</string>
    <key>NSHighResolutionCapable</key>
    <true/>
    <key>NSPrincipalClass</key>
    <string>NSApplication</string>
    <key>LSApplicationCategoryType</key>
    <string>public.app-category.utilities</string>
</dict>
</plist>
EOF

echo "[5/5] Signing bundle and clearing quarantine attributes..."
xattr -cr "$APP" 2>/dev/null || true
codesign --force --sign - "$APP/Contents/Helpers/cnwow-helper"
codesign --force --deep --sign - "$APP"
codesign --verify --deep --strict "$APP"

echo "Build complete: $APP"

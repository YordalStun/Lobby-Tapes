#!/bin/bash
# Makes "Lobby Tapes.app" and a zip of it in mac/out. Runs on a Mac.
set -euo pipefail
cd "$(dirname "$0")"
BUILD="$(tr -d '[:space:]' < PORT_OF)"; VER="$(tr -d '[:space:]' < ../VERSION)"
swift build -c release --arch arm64 --arch x86_64
BIN="$(swift build -c release --arch arm64 --arch x86_64 --show-bin-path)"
APP="out/Lobby Tapes.app"; rm -rf out; mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources" out/icon.iconset
cp "$BIN/LobbyTapes" "$APP/Contents/MacOS/LobbyTapes"
cp Resources/* "$APP/Contents/Resources/"
# The same themes as on Windows, all of them inside: nothing has to be fetched.
mkdir "$APP/Contents/Resources/themes" && cp -R ../themes/forest ../themes/deep-sea "$APP/Contents/Resources/themes/"
for s in 16 32 128 256 512; do
  sips -z $s $s icon.png --out out/icon.iconset/icon_${s}x${s}.png >/dev/null
  sips -z $((s * 2)) $((s * 2)) icon.png --out out/icon.iconset/icon_${s}x${s}@2x.png >/dev/null
done
iconutil -c icns out/icon.iconset -o "$APP/Contents/Resources/AppIcon.icns"; rm -r out/icon.iconset
cat > "$APP/Contents/Info.plist" <<P
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>CFBundleIdentifier</key><string>com.lobbytapes.mac</string>
  <key>CFBundleName</key><string>Lobby Tapes</string>
  <key>CFBundleExecutable</key><string>LobbyTapes</string>
  <key>CFBundleIconFile</key><string>AppIcon</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleShortVersionString</key><string>$VER</string>
  <key>CFBundleVersion</key><string>$BUILD</string>
  <key>LSMinimumSystemVersion</key><string>13.0</string>
  <key>LSApplicationCategoryType</key><string>public.app-category.video</string>
  <key>NSHighResolutionCapable</key><true/>
  <key>NSMicrophoneUsageDescription</key><string>Your voice goes on a track of its own in your recordings.</string>
  <key>NSLocalNetworkUsageDescription</key><string>To reach your crew's server when it's in your own home.</string>
  <!-- The crew's server has a certificate authority of its own. The app checks it itself, more strictly than the system would. -->
  <key>NSAppTransportSecurity</key><dict><key>NSAllowsArbitraryLoads</key><true/></dict>
</dict></plist>
P
codesign --force --deep -s "${SIGN_AS:--}" "$APP"
codesign --verify --deep --strict "$APP"
(cd out && ditto -c -k --keepParent "Lobby Tapes.app" "LobbyTapes-$VER-mac-for-build$BUILD.zip")
ls -la out

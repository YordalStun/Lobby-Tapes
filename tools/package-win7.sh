#!/usr/bin/env bash
# The server for a 64-bit Windows 7 PC, made for a LAN party. Not part of the releases.
# It is the same server as the release with the number you give, and says it is that build: the app compares
# the numbers. Run it from that release's code plus the Windows 7 changes.
# Usage: tools/package-win7.sh <build number> [out-dir]
set -euo pipefail
cd "$(dirname "$0")/.."
export GL_FORCE_BUILD="${1:?which release does it go with? For example: tools/package-win7.sh 269}"
OUT="${2:-out}"; B=build/win7
tools/build-openssl-win64.sh
WIN7=1 tools/build-ffmpeg-win64.sh
cmake -S . -B "$B" -G Ninja -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-w64-x86_64.cmake -DGL_WIN7=ON -DGL_CLIENT=OFF
cmake --build "$B"

STAMP="$(cat "$B/generated/gl/build_info.h.txt")"
NAME="LobbyTapesServer-$(echo "$STAMP" | awk '{print $1 "-build" $3}')-win7-x64"
D="$OUT/$NAME"; rm -rf "$D" "$D.zip"; mkdir -p "$D/licenses"
cp "$B/server/gl_server.exe" third_party/ffmpeg-win7/bin/{ffmpeg,ffprobe}.exe third_party/ffmpeg-win7/bin/*.dll "$D/"
cp third_party/openssl-win64/LICENSE-OpenSSL.txt third_party/ffmpeg-win7/LICENSE-*.txt "$D/licenses/"
sed 's/$/\r/' docs/WINDOWS7.md > "$D/README-WINDOWS7.txt"  # Notepad there needs the \r
sed 's/$/\r/' docs/SERVER.md > "$D/README.txt"
echo "$STAMP, Windows 7" > "$D/BUILD.txt"
tools/check-win7-imports.py "$D"
(cd "$OUT" && zip -qr "$NAME.zip" "$NAME")
echo "Packaged $OUT/$NAME.zip"

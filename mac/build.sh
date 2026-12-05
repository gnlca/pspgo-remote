#!/bin/sh
set -eu
cd "$(dirname "$0")"
app="${1:-../dist/PSP Go Remote.app}"
mkdir -p "$app/Contents/MacOS"
cp Info.plist "$app/Contents/Info.plist"
build=$(mktemp -d)
trap 'rm -rf "$build"' EXIT
for arch in arm64 x86_64; do
    xcrun swiftc -O -target "${arch}-apple-macosx13.0" ./*.swift -o "$build/$arch"
done
xcrun lipo -create "$build/arm64" "$build/x86_64" -output "$app/Contents/MacOS/PSPGoRemote"
identity="${CODESIGN_IDENTITY:-}"
if [ -z "$identity" ]; then
    identity=$(security find-identity -v -p codesigning 2>/dev/null | awk -F'"' '/Apple Development:/ {print $2; exit}')
fi
codesign --force --sign "${identity:--}" --identifier dev.ndrt.psp-go-remote "$app"
codesign --verify --strict "$app"

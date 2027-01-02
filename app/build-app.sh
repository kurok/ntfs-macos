#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Build ntfs-macos.app (T-M7-187) with the Xcode command line tools.
# Usage: app/build-app.sh BUILD_DIR OUT_DIR
#   BUILD_DIR  a CMake build directory that has the library ntfsmac_cli; the Swift build goes to its app-swift
#   OUT_DIR    gets ntfs-macos.app, with an ad-hoc signature and the hardened runtime
set -eu
[ $# -eq 2 ] || { echo "usage: build-app.sh BUILD_DIR OUT_DIR" >&2; exit 2; }
here=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
build=$(CDPATH='' cd -- "$1" && pwd)
mkdir -p "$2"
out=$(CDPATH='' cd -- "$2" && pwd)
version=$(sed -n 's/^project(ntfs-macos VERSION \([0-9][0-9.]*\).*/\1/p' "$here/../CMakeLists.txt")
[ -n "$version" ] || { echo "build-app: no version in CMakeLists.txt" >&2; exit 1; }
s=$build/app-swift
NTFSMAC_BUILD_DIR=$build swift build --package-path "$here" -c release --product NtfsmacApp --scratch-path "$s/build" \
	--cache-path "$s/cache" --config-path "$s/config" --security-path "$s/security" \
	-Xswiftc -warnings-as-errors -Xswiftc -gnone -Xswiftc -file-prefix-map -Xswiftc "$here=app"
app=$out/ntfs-macos.app
rm -rf "$app"
mkdir -p "$app/Contents/MacOS" "$app/Contents/Resources"
# the symbol table names the object files with their full paths
strip -x -o "$app/Contents/MacOS/ntfs-macos" "$s/build/release/NtfsmacApp"
sed "s/@VERSION@/$version/g" "$here/Support/Info.plist" >"$app/Contents/Info.plist"
plutil -lint -s "$app/Contents/Info.plist"
cp -X "$here/Support/AppIcon.icns" "$app/Contents/Resources/AppIcon.icns"
codesign --force -s - -o runtime "$app"
codesign --verify --strict "$app"
echo "build-app: $app"

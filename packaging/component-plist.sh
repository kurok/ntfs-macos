#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Write the component property list for pkgbuild (ADR-033): the Mac app goes to the path of the manifest and nowhere
# else. pkgbuild's default is "relocatable": the Installer then looks for a program with the same identifier, also in
# a folder of a user, and installs over that one.
# Usage: packaging/component-plist.sh PAYLOAD_ROOT OUT
set -eu
[ $# -eq 2 ] || { echo "usage: component-plist.sh PAYLOAD_ROOT OUT" >&2; exit 2; }
pkgbuild --analyze --root "$1" "$2" >/dev/null
[ "$(plutil -extract 0.RootRelativeBundlePath raw -o - "$2")" = "Library/Application Support/ntfs-macos/ntfs-macos.app" ] ||
	{ echo "component-plist: the payload does not have the app as its bundle" >&2; exit 1; }
! plutil -extract 1 xml1 -o /dev/null "$2" 2>/dev/null || { echo "component-plist: the payload has another bundle" >&2; exit 1; }
plutil -replace 0.BundleIsRelocatable -bool NO "$2"
plutil -replace 0.BundleIsVersionChecked -bool NO "$2"
plutil -replace 0.BundleOverwriteAction -string upgrade "$2"

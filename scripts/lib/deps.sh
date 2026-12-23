# SPDX-License-Identifier: GPL-2.0-or-later
# shellcheck shell=sh
#
# Reads third_party/deps.lock (one line per entry: name version url sha256). scripts/build-ntfs3g.sh and
# scripts/fetch-deps.sh do not use it: they are copied into a guest without this directory.

# deps_get LOCK NAME FIELD: a field of the entry NAME of the lock file LOCK: version, url, sha256, or file (the name of the
# file in third_party/cache, which is the last part of the url). No output when there is no such entry.
deps_get() {
	awk -v name="$2" -v field="$3" '
		BEGIN {
			col["version"] = 2; col["url"] = 3; col["file"] = 3; col["sha256"] = 4
			if (!(field in col)) { print "deps_get: no field " field >"/dev/stderr"; exit 2 }
		}
		$1 == name {
			v = $(col[field])
			if (field == "file") { n = split(v, part, "/"); v = part[n] }
			print v
		}' "$1"
}

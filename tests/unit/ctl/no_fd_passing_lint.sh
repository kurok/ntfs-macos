#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# The product code passes no descriptor over a socket (SCM_RIGHTS). The daemon got its control socket from
# a short child in that way (T-M7-70). While a socket is on its way, the collector of lost descriptors in the
# macOS kernel can take it for garbage and mark it as closed for reading. Then each connection that the
# daemon accepts looks closed by the client, until the daemon starts again. It is a race with every other
# process that passes descriptors, so a normal test sees it seldom: found in the parallel runs of T-M7-84.
#
# Usage: no_fd_passing_lint.sh DIR   (DIR is src)
set -eu

dir=${1:-}
[ -d "$dir" ] || { echo "usage: no_fd_passing_lint.sh DIR" >&2; exit 2; }
# Comments are left out, so they may name what the code must not use. A file that cannot be read is an error.
rc=0
# shellcheck disable=SC2016
find "$dir" -type f \( -name '*.c' -o -name '*.h' -o -name '*.m' \) -exec perl -e '
	my ($n, $bad) = (0, 0);
	for my $f (@ARGV) {
		open(my $h, "<", $f) or do { print STDERR "no_fd_passing_lint: $f: $!\n"; exit 2 };
		local $/; my $t = <$h>; $n++;
		# strings and characters (\x27 is the quote) are matched first and kept: they may contain // or /*
		$t =~ s{("(?:\\.|[^"\\\n])*"|\x27(?:\\.|[^\x27\\\n])*\x27)|/\*.*?\*/|//[^\n]*}{ my ($s, $c) = ($1, $&); $c =~ tr/\n//cd unless defined $s; $c }gse;
		my $l = 0;
		for (split /\n/, $t) { $l++; if (/SCM_RIGHTS|cmsg_type|CMSG_[A-Z]/) { print "$f:$l:$_\n"; $bad = 1 } }
	}
	print "no_fd_passing_lint: $n files read\n";
	exit $bad;' {} + || rc=$?
if [ "$rc" -ne 0 ]; then
	echo "no_fd_passing_lint: FAIL: a descriptor is passed over a socket (see the head of this script), or a file was not read" >&2
	exit 1
fi
[ -n "$(find "$dir" -type f -name '*.c' | head -1)" ] || { echo "no_fd_passing_lint: no C file in $dir" >&2; exit 2; }

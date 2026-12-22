# shellcheck shell=sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# The number of tests that ctest runs at the same time (sourced, POSIX sh). Shared by scripts/test-all.sh,
# scripts/ci-local.sh and tests/unit/probe/inner.sh.
#
#   ntfsmac_ctest_jobs [CPUS]   print the number for `ctest -j`: the processors of this machine, at most 12
#                               (more was not tried, T-M7-84). CPUS is the processor cap of a container
#                               (`docker run --cpus`, NTFS_LINUX_CPUS), which nproc does not see; empty: no cap.
#
# The number is always given: `ctest -j` without one needs CMake 3.29, and the minimum is 3.28.

ntfsmac_ctest_jobs() {
	_n=${1:-}
	[ -n "$_n" ] || _n=$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 1)
	_n=${_n%%.*} # docker takes a fraction of a processor too
	case $_n in '' | *[!0-9]* | 0) _n=1 ;; esac
	[ "$_n" -le 12 ] || _n=12
	printf '%s\n' "$_n"
}

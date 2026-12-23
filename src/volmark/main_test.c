/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Test build of ntfsmac-volmark: the same code with extra options (--stop-before-write, --no-alarm and, in
 * a build with NTFSMAC_TEST_SEAMS, --read-error-at). Never installed; the product binary is
 * ntfsmac-volmark (main.c).
 */
#include "../common/posix.h"
#include "volmark.h"

int main(int argc, char **argv)
{
	return volmark_main(argc, argv, true);
}

/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-SBX-12: this file uses one test seam of the daemon, the expression SEAM. seam_leak.sh compiles it for each
 * seam without NTFSMAC_TEST_SEAMS, which the compiler must refuse, and with it, which must pass, so that the
 * first failure can only be the seam (T-M4-06, audit L5; each seam alone: T-M7-119).
 */
#include "internal.h"
#include "mounts.h"
#include "options.h"
#include "spawn_config.h"
#include "unmount_impl.h"
#include "unreaped.h"

int main(void)
{
	(void)(SEAM);
	return 0;
}

/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_TIME_LIMITS_H
#define NTFSMAC_TIME_LIMITS_H

/*
 * Time limits, in seconds, of the two helpers that the daemon runs on a device (docs/ARCHITECTURE.md
 * sections 3.1, 3.6 and 4.1). The daemon kills a helper at its limit. The helper stops itself a little
 * earlier with an alarm, so that a slow device gives an exit status and not a killed process. The daemon
 * and the helpers take the numbers from here, and the compiler checks their order (T-M7-113).
 */

/* ntfsmac-probe, from its start to its verdict. The budget of the name scan is in src/probe/probe_core.h. */
#define NTFSMAC_PROBE_LIMIT_S 20u
#define NTFSMAC_PROBE_ALARM_S 19u

/* ntfsmac-volmark, from its start to the mark `w`; a write that has begun has a limit of its own. */
#define NTFSMAC_VOLMARK_LIMIT_S 20u
#define NTFSMAC_VOLMARK_ALARM_S 19u

_Static_assert(NTFSMAC_PROBE_ALARM_S < NTFSMAC_PROBE_LIMIT_S,
	       "the probe must stop itself before the daemon kills it");
_Static_assert(NTFSMAC_VOLMARK_ALARM_S < NTFSMAC_VOLMARK_LIMIT_S,
	       "volmark must stop itself before the daemon kills it");

#endif

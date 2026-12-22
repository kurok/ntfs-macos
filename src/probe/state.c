/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "state.h"

#define RS(x) NTFSMAC_PROBE_REASON_BIT(NTFSMAC_PROBE_REASON_##x)

/*
 * The codes of checks 2 to 6 that both repair gates refuse in any case. A list of what stops the
 * probe, not of what lets it go on: a code that is added later is not in it, so the walk runs.
 * tests/unit/probe/test_early_stop.c compares the list with the gates of src/policy/policy.c.
 */
#define REPAIRS_REFUSED                                                                       \
	(RS(MOUNT_FAILED) | RS(FLAG_CHKDSK_UNDERWAY) | RS(FLAG_PENDING_WORK) |                 \
	 RS(FLAG_UNKNOWN_BITS) | RS(LOG_UNCLEAN) | RS(LOG_V2) | RS(LOG_UNREADABLE) |           \
	 RS(HIBER_SIGNATURE) | RS(HIBER_WAKE) | RS(HIBER_SHORT) | RS(HIBER_UNREADABLE) |       \
	 RS(VERSION_UNKNOWN))

int probe_state_rank(ntfsmac_probe_state s)
{
	return ntfsmac_probe_state_severity(s);
}

ntfsmac_probe_state probe_state_of_reason(ntfsmac_probe_reason r)
{
	switch (r) {
	case NTFSMAC_PROBE_REASON_NOT_NTFS:
	case NTFSMAC_PROBE_REASON_BITLOCKER:
		return NTFSMAC_PROBE_STATE_UNSUPPORTED;
	case NTFSMAC_PROBE_REASON_MOUNT_FAILED:
		return NTFSMAC_PROBE_STATE_CORRUPT;
	case NTFSMAC_PROBE_REASON_MFTMIRR_STALE:
		return NTFSMAC_PROBE_STATE_MIRROR_SPLIT;
	case NTFSMAC_PROBE_REASON_HIBER_SIGNATURE:
	case NTFSMAC_PROBE_REASON_HIBER_WAKE:
	case NTFSMAC_PROBE_REASON_HIBER_SHORT:
		return NTFSMAC_PROBE_STATE_HIBERNATED;
	case NTFSMAC_PROBE_REASON_LOG_V2:
		return NTFSMAC_PROBE_STATE_FAST_STARTUP;
	case NTFSMAC_PROBE_REASON_LOG_UNCLEAN:
		return NTFSMAC_PROBE_STATE_UNCLEAN_LOG;
	case NTFSMAC_PROBE_REASON_FLAG_DIRTY:
	case NTFSMAC_PROBE_REASON_FLAG_CHKDSK_UNDERWAY:
	case NTFSMAC_PROBE_REASON_FLAG_PENDING_WORK:
	case NTFSMAC_PROBE_REASON_FLAG_UNKNOWN_BITS:
		return NTFSMAC_PROBE_STATE_DIRTY_FLAG;
	case NTFSMAC_PROBE_REASON_NAMES_NOT_NFC:
		return NTFSMAC_PROBE_STATE_NAMES_NOT_NFC;
	case NTFSMAC_PROBE_REASON_LOG_UNREADABLE:
	case NTFSMAC_PROBE_REASON_HIBER_UNREADABLE:
	case NTFSMAC_PROBE_REASON_VERSION_UNKNOWN:
	case NTFSMAC_PROBE_REASON_CHECK_FAILED:
	case NTFSMAC_PROBE_REASON_NAMES_TIMED_OUT:
	case NTFSMAC_PROBE_REASON_COUNT_:
	default:
		return NTFSMAC_PROBE_STATE_UNKNOWN;
	}
}

ntfsmac_probe_state probe_state_of_reasons(uint32_t reasons)
{
	ntfsmac_probe_state best = NTFSMAC_PROBE_STATE_CLEAN;
	unsigned r;

	for (r = 0; r < (unsigned)NTFSMAC_PROBE_REASON_COUNT_; r++) {
		ntfsmac_probe_state s;

		if (!(reasons & NTFSMAC_PROBE_REASON_BIT(r)))
			continue;
		s = probe_state_of_reason((ntfsmac_probe_reason)r);
		if (probe_state_rank(s) > probe_state_rank(best))
			best = s;
	}
	return best;
}

bool probe_repairs_refused(uint32_t reasons)
{
	return (reasons & REPAIRS_REFUSED) != 0;
}

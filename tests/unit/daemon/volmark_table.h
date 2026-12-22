/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_TEST_VOLMARK_TABLE_H
#define NTFSMAC_TEST_VOLMARK_TABLE_H

/*
 * U-DMN-VMK-01 (T-M7-76): every way a volmark run can end without success, and what it did to the
 * disk. One table for the two pure functions (volmark_result_test.c) and for the four callers:
 * `set` and `clear` (session_test.c), `clear_dirty` and `sync_mirror` (privops_test.c).
 */
#include <stdbool.h>
#include <stddef.h>

#include "internal.h"

/* What the callers must make of it. */
typedef enum vmk_effect {
	VMK_NOTHING, /* nothing was written */
	VMK_BINDING, /* nothing was written: not the volume that was checked */
	VMK_MAYBE    /* a write may have been cut */
} vmk_effect;

typedef struct vmk_row {
	ntfsmac_dmn_status st; /* the status that comes with it */
	int code;              /* exit code, 128 + signal, or a code of the spawn module (own = true) */
	bool own;              /* a code of the spawn module or of the daemon's binding: never mapped */
	bool go;               /* volmark had the go byte */
	int want;              /* the `*exit_code` that the callers get */
	vmk_effect effect;
} vmk_row;

#define VMK_EXIT(code, go, want, effect) {NTFSMAC_DMN_E_IO, code, false, go, want, effect}

static const vmk_row vmk_rows[] = {
	/* codes of the spawn module; the go byte is part of their meaning */
	{NTFSMAC_DMN_E_BUSY, -4, true, false, -4, VMK_MAYBE}, /* not reaped: nobody can say */
	{NTFSMAC_DMN_E_BUSY, -4, true, true, -4, VMK_MAYBE},
	{NTFSMAC_DMN_E_IO, -3, true, false, -3, VMK_NOTHING},     /* not started */
	{NTFSMAC_DMN_E_DENIED, -3, true, false, -3, VMK_NOTHING}, /* the sandbox profile is missing or not trusted */
	{NTFSMAC_DMN_E_TIMEOUT, -2, true, true, -2, VMK_MAYBE},
	{NTFSMAC_DMN_E_IO, -2, true, true, -2, VMK_MAYBE},
	{NTFSMAC_DMN_E_TIMEOUT, -1, true, false, -1, VMK_NOTHING},
	{NTFSMAC_DMN_E_IO, -1, true, false, -1, VMK_NOTHING},
	/* the daemon's own binding failed: volmark was not started */
	{NTFSMAC_DMN_E_DENIED, 15, true, false, 15, VMK_BINDING},
	/* exit 0, but the caller found sector 0 changed */
	VMK_EXIT(0, false, 0, VMK_MAYBE),
	VMK_EXIT(0, true, 0, VMK_MAYBE),
	/* not a code of volmark: only the go byte decides (65 and 71: sandbox-exec did not start it) */
	VMK_EXIT(1, false, -1, VMK_NOTHING),
	VMK_EXIT(1, true, 1, VMK_MAYBE),
	VMK_EXIT(65, false, -1, VMK_NOTHING),
	VMK_EXIT(65, true, 65, VMK_MAYBE),
	VMK_EXIT(71, false, -1, VMK_NOTHING),
	VMK_EXIT(71, true, 71, VMK_MAYBE),
	VMK_EXIT(143, false, -1, VMK_NOTHING),
	VMK_EXIT(143, true, 143, VMK_MAYBE),
	/* volmark's codes from before the go byte; after it they contradict the byte: in doubt, maybe */
	VMK_EXIT(2, false, 2, VMK_NOTHING),
	VMK_EXIT(2, true, -2, VMK_MAYBE),
	VMK_EXIT(3, false, 3, VMK_NOTHING),
	VMK_EXIT(3, true, -2, VMK_MAYBE),
	VMK_EXIT(10, false, 10, VMK_NOTHING),
	VMK_EXIT(10, true, -2, VMK_MAYBE),
	VMK_EXIT(11, false, 11, VMK_NOTHING),
	VMK_EXIT(11, true, -2, VMK_MAYBE),
	VMK_EXIT(13, false, 13, VMK_NOTHING),
	VMK_EXIT(13, true, -2, VMK_MAYBE),
	VMK_EXIT(15, false, 15, VMK_BINDING),
	VMK_EXIT(15, true, -2, VMK_MAYBE),
	/* volmark's codes for a write, sync or read-back that failed: maybe, whatever the go byte says */
	VMK_EXIT(12, false, 12, VMK_MAYBE),
	VMK_EXIT(12, true, 12, VMK_MAYBE),
	VMK_EXIT(14, false, 14, VMK_MAYBE),
	VMK_EXIT(14, true, 14, VMK_MAYBE),
};
#define VMK_NROWS (sizeof vmk_rows / sizeof vmk_rows[0])

/* The `*exit_code` that a caller gets for a row, through the real function of the spawn module. */
static inline int vmk_code(const vmk_row *r)
{
	return r->own ? r->code : ntfsmac_volmark_result(r->code, r->go);
}

/* The failing checks do not name the row: say it once per row that added a failure. */
#define VMK_NAME_ROW(before, r, who)                                                                        \
	do {                                                                                                \
		if (g_failures != (before))                                                                 \
			fprintf(stderr, "  in %s: status %s, code %d, go byte %s\n", (who),                 \
				ntfsmac_dmn_status_name((r)->st), (r)->code, (r)->go ? "sent" : "not sent"); \
	} while (0)

#endif

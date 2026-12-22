/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-DMN-VMK-01 (T-M7-76), the two pure functions behind every volmark result: the code that the
 * callers get (ntfsmac_volmark_result()) and what it says about the disk (ntfsmac_volmark_classify()).
 */
#include "check.h"
#include "volmark_table.h"

int main(void)
{
	size_t i;
	int code;

	for (i = 0; i < VMK_NROWS; i++) {
		const vmk_row *r = &vmk_rows[i];
		int before = g_failures;

		code = vmk_code(r);
		CHECK_EQ_INT(code, r->want);
		CHECK_EQ_INT(ntfsmac_volmark_classify(code),
			     r->effect == VMK_NOTHING   ? NTFSMAC_VOLMARK_WROTE_NOTHING
			     : r->effect == VMK_BINDING ? NTFSMAC_VOLMARK_WRONG_DEVICE
							: NTFSMAC_VOLMARK_MAY_HAVE_WRITTEN);
		VMK_NAME_ROW(before, r, "the pure functions");
	}

	/* every other status: harmless only without the go byte, never harmless after it */
	for (code = 1; code <= 255; code++) {
		CHECK_EQ_INT(ntfsmac_volmark_classify(ntfsmac_volmark_result(code, true)),
			     NTFSMAC_VOLMARK_MAY_HAVE_WRITTEN);
		if ((code >= 4 && code <= 9) || code >= 16)
			CHECK_EQ_INT(ntfsmac_volmark_result(code, false), -1);
	}
	CHECK_EQ_INT(ntfsmac_volmark_classify(-5), NTFSMAC_VOLMARK_MAY_HAVE_WRITTEN); /* no such code yet */

	if (g_failures != 0) {
		fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	return 0;
}

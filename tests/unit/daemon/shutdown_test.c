/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-DMN-SD-*: the order of the stop of one volume at SIGTERM (shutdown.c, T-M7-20). shutdown_vol()
 * in main.c takes every decision from ntfsmac_shutdown_next(), so this is the order the daemon uses:
 * a refused plain unmount is followed by a forced one with the worker alive, never by a kill.
 */
#include "check.h"
#include "internal.h"

#define W NTFSMAC_SHUTDOWN_WORKER_WAIT_MS

static const ntfsmac_dmn_status failures[] = {
	NTFSMAC_DMN_E_BUSY, NTFSMAC_DMN_E_TIMEOUT, NTFSMAC_DMN_E_IO, NTFSMAC_DMN_E_STATE,
	NTFSMAC_DMN_E_INVAL, NTFSMAC_DMN_E_DENIED, NTFSMAC_DMN_E_RANGE, NTFSMAC_DMN_E_NOTIMPL,
};
#define NFAIL (sizeof failures / sizeof failures[0])

/*
 * Runs the loop of shutdown_vol() against a fake: the plain unmount answered `plain`, a forced one
 * answers `forced`, and the worker ends after `ends_after_ms` of waiting (or never: ~0u). Returns the
 * last step (KILL or TEARDOWN) and counts the forced unmounts and the time waited.
 */
static ntfsmac_shutdown_step run(ntfsmac_dmn_status plain, ntfsmac_dmn_status forced_answer,
				 unsigned ends_after_ms, unsigned *n_forced, unsigned *waited_out)
{
	ntfsmac_dmn_status forced = NTFSMAC_DMN_OK;
	bool forced_tried = false;
	unsigned waited = 0, steps = 0;
	ntfsmac_shutdown_step st;

	*n_forced = 0;
	for (;;) {
		bool alive = waited < ends_after_ms;

		st = ntfsmac_shutdown_next(plain, forced_tried, forced, alive, waited);
		if (st == NTFSMAC_SD_KILL || st == NTFSMAC_SD_TEARDOWN || ++steps > 1000u)
			break;
		if (st == NTFSMAC_SD_FORCE_UNMOUNT) {
			forced = forced_answer;
			forced_tried = true;
			(*n_forced)++;
			continue;
		}
		waited += 50;
	}
	*waited_out = waited;
	return st;
}

int main(void)
{
	unsigned i, nf, waited;

	/* U-DMN-SD-01: plain unmount refused (busy, time-out, any failure), worker alive: force, never kill */
	for (i = 0; i < NFAIL; i++) {
		CHECK_EQ_INT(ntfsmac_shutdown_next(failures[i], false, NTFSMAC_DMN_OK, true, 0),
			     NTFSMAC_SD_FORCE_UNMOUNT);
		/* also when time has somehow passed: the forced unmount still comes before any kill */
		CHECK_EQ_INT(ntfsmac_shutdown_next(failures[i], false, NTFSMAC_DMN_OK, true, W),
			     NTFSMAC_SD_FORCE_UNMOUNT);
	}
	/* `forced` is not read before a forced unmount was tried */
	CHECK_EQ_INT(ntfsmac_shutdown_next(NTFSMAC_DMN_E_BUSY, false, NTFSMAC_DMN_E_BUSY, true, 0),
		     NTFSMAC_SD_FORCE_UNMOUNT);
	/* the worker already ended by itself: no forced unmount from here (the teardown removes the mount) */
	CHECK_EQ_INT(ntfsmac_shutdown_next(NTFSMAC_DMN_E_BUSY, false, NTFSMAC_DMN_OK, false, 0),
		     NTFSMAC_SD_TEARDOWN);
	/* a busy plain unmount and a worker that ends after the forced one: no kill at all */
	CHECK_EQ_INT(run(NTFSMAC_DMN_E_BUSY, NTFSMAC_DMN_OK, 300u, &nf, &waited), NTFSMAC_SD_TEARDOWN);
	CHECK_EQ_INT(nf, 1);

	/* U-DMN-SD-02: an unmount succeeded: wait up to the bound, then kill; an end inside it: teardown */
	CHECK_EQ_INT(ntfsmac_shutdown_next(NTFSMAC_DMN_OK, false, NTFSMAC_DMN_OK, true, 0), NTFSMAC_SD_WAIT_WORKER);
	CHECK_EQ_INT(ntfsmac_shutdown_next(NTFSMAC_DMN_OK, false, NTFSMAC_DMN_OK, true, W - 50u),
		     NTFSMAC_SD_WAIT_WORKER);
	CHECK_EQ_INT(ntfsmac_shutdown_next(NTFSMAC_DMN_OK, false, NTFSMAC_DMN_OK, true, W), NTFSMAC_SD_KILL);
	CHECK_EQ_INT(ntfsmac_shutdown_next(NTFSMAC_DMN_OK, false, NTFSMAC_DMN_OK, false, 400u), NTFSMAC_SD_TEARDOWN);
	for (i = 0; i < NFAIL; i++) {
		/* forced after a refused plain one */
		CHECK_EQ_INT(ntfsmac_shutdown_next(failures[i], true, NTFSMAC_DMN_OK, true, 0),
			     NTFSMAC_SD_WAIT_WORKER);
		CHECK_EQ_INT(ntfsmac_shutdown_next(failures[i], true, NTFSMAC_DMN_OK, true, W - 50u),
			     NTFSMAC_SD_WAIT_WORKER);
		CHECK_EQ_INT(ntfsmac_shutdown_next(failures[i], true, NTFSMAC_DMN_OK, true, W), NTFSMAC_SD_KILL);
		CHECK_EQ_INT(ntfsmac_shutdown_next(failures[i], true, NTFSMAC_DMN_OK, false, 100u),
			     NTFSMAC_SD_TEARDOWN);
	}
	CHECK_EQ_INT(run(NTFSMAC_DMN_OK, NTFSMAC_DMN_E_BUSY, 1000u, &nf, &waited), NTFSMAC_SD_TEARDOWN);
	CHECK_EQ_INT(nf, 0); /* a plain unmount that worked is never followed by a forced one */
	CHECK_EQ_INT(waited, 1000u);
	CHECK_EQ_INT(run(NTFSMAC_DMN_OK, NTFSMAC_DMN_OK, ~0u, &nf, &waited), NTFSMAC_SD_KILL);
	CHECK_EQ_INT(nf, 0);
	CHECK_EQ_INT(waited, W);
	CHECK_EQ_INT(run(NTFSMAC_DMN_E_TIMEOUT, NTFSMAC_DMN_OK, ~0u, &nf, &waited), NTFSMAC_SD_KILL);
	CHECK_EQ_INT(nf, 1);
	CHECK_EQ_INT(waited, W);

	/* U-DMN-SD-03: plain and forced both failed: kill at once, with no wait */
	for (i = 0; i < NFAIL; i++) {
		unsigned j;

		for (j = 0; j < NFAIL; j++) {
			CHECK_EQ_INT(ntfsmac_shutdown_next(failures[i], true, failures[j], true, 0), NTFSMAC_SD_KILL);
			CHECK_EQ_INT(run(failures[i], failures[j], ~0u, &nf, &waited), NTFSMAC_SD_KILL);
			CHECK_EQ_INT(nf, 1);
			CHECK_EQ_INT(waited, 0);
		}
		/* a worker that ended anyway is not killed */
		CHECK_EQ_INT(ntfsmac_shutdown_next(failures[i], true, NTFSMAC_DMN_E_BUSY, false, 0),
			     NTFSMAC_SD_TEARDOWN);
	}

	if (g_failures) {
		fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	return 0;
}

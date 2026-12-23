/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-DMN-SD-*: the order of the stop of one volume at SIGTERM (shutdown.c, T-M7-20): the decision
 * ntfsmac_shutdown_next() and the loop ntfsmac_shutdown_run() that shutdown_vol() in main.c calls, with
 * operations of a fake: a refused plain unmount is followed by a forced one with the worker alive, never by a kill.
 */
#include <string.h>

#include "check.h"
#include "internal.h"
#include "ntfsmac/log.h"

#define W NTFSMAC_SHUTDOWN_WORKER_WAIT_MS

static const ntfsmac_dmn_status failures[] = {
	NTFSMAC_DMN_E_BUSY, NTFSMAC_DMN_E_TIMEOUT, NTFSMAC_DMN_E_IO, NTFSMAC_DMN_E_STATE,
	NTFSMAC_DMN_E_INVAL, NTFSMAC_DMN_E_DENIED, NTFSMAC_DMN_E_RANGE, NTFSMAC_DMN_E_NOTIMPL,
};
#define NFAIL (sizeof failures / sizeof failures[0])

/* The operations of the loop: a worker that ends after `ends_after_ms` of waiting (~0u: never). */
typedef struct fake {
	unsigned ends_after_ms, waited, forced;
	ntfsmac_dmn_status forced_answer;
} fake;

static bool f_ended(void *ctx, int *exit_status)
{
	const fake *f = ctx;

	CHECK_EQ_INT(*exit_status, -1); /* what is reported for a worker that is gone without a status */
	if (f->waited < f->ends_after_ms)
		return false;
	*exit_status = 7;
	return true;
}

static ntfsmac_dmn_status f_force(void *ctx)
{
	fake *f = ctx;

	f->forced++;
	return f->forced_answer;
}

static void f_sleep(void *ctx, unsigned ms)
{
	((fake *)ctx)->waited += ms;
}

static char g_line[256]; /* the last line of the log */

static void sink(ntfsmac_log_level level, const char *msg, void *ctx)
{
	(void)level;
	(void)ctx;
	snprintf(g_line, sizeof g_line, "%s", msg);
}

/*
 * Runs the daemon's loop against the fake: the plain unmount answered `plain`, a forced one answers
 * `forced`. Returns the last step (KILL or TEARDOWN) and counts the forced unmounts and the time waited.
 * U-DMN-SD-04: the exit status and the line of the log, which the guest tests search for.
 */
static ntfsmac_shutdown_step run(ntfsmac_dmn_status plain, ntfsmac_dmn_status forced_answer,
				 unsigned ends_after_ms, unsigned *n_forced, unsigned *waited_out)
{
	fake f = { .ends_after_ms = ends_after_ms, .forced_answer = forced_answer };
	const ntfsmac_shutdown_ops ops = { &f, f_ended, f_force, f_sleep };
	int es = 0;
	ntfsmac_shutdown_step st = ntfsmac_shutdown_run("disk4s1", plain, &ops, &es);

	*n_forced = f.forced;
	*waited_out = f.waited;
	CHECK_EQ_INT(es, st == NTFSMAC_SD_TEARDOWN ? 7 : 0);
	CHECK(strcmp(g_line, st == NTFSMAC_SD_TEARDOWN ? "disk4s1: shutdown: the worker ended (status 7)"
			     : f.waited >= W ? "disk4s1: shutdown: the worker is still running after the wait; it is killed"
					     : "disk4s1: shutdown: the worker is still running after a failed forced "
					       "unmount; it is killed") == 0);
	return st;
}

int main(void)
{
	unsigned i, nf, waited;

	ntfsmac_log_set_sink(sink, NULL);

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
	CHECK_EQ_INT(run(NTFSMAC_DMN_E_BUSY, NTFSMAC_DMN_OK, 0u, &nf, &waited), NTFSMAC_SD_TEARDOWN);
	CHECK(nf == 0 && waited == 0);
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

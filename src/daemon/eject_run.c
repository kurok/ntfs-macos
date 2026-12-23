/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * One eject of a disk: the rule, the request to macOS and what the user is told (eject.h). Nothing waits here:
 * the answer and the time limit are two jobs on the volume's queue, and the first one tells the user. A stop of
 * the daemon does not wait for them. The job has all it needs: when the answer comes, the disk can be gone and the
 * record of the volume in use for another one.
 */
#include "eject.h"

#if defined(__APPLE__)

#include <dispatch/dispatch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ntfsmac/log.h"

typedef struct eject_job {
	dispatch_queue_t q;
	char bsd[32];
	char label[NTFSMAC_LABEL_PART_SIZE];
	ntfsmac_session_report report;
	uint32_t answer;
	bool told;
	unsigned refs; /* the jobs that still come */
} eject_job;

static void tell(const char *bsd, const char *label, bool clean, ntfsmac_session_report report,
		 ntfsmac_eject_why why, const char *detail)
{
	ntfsmac_teardown_note n = ntfsmac_eject_notice(clean, report, why);

	if (why == NTFSMAC_EJECT_OK)
		NTFSMAC_LOGI("%s: the disk was ejected", bsd);
	else
		NTFSMAC_LOGW("%s: the disk was not ejected: %s%s%s", bsd, ntfsmac_eject_why_name(why),
			     detail[0] != '\0' ? ", " : "", detail);
	(void)ntfsmac_notify_post(n.kind, label, n.reason);
}

static void job_drop(eject_job *j)
{
	if (--j->refs == 0) /* only on the volume's queue */
		free(j);
}

static void answer_run(void *arg)
{
	eject_job *j = arg;
	char detail[32];

	snprintf(detail, sizeof detail, "status 0x%08x", (unsigned)j->answer);
	if (j->told)
		NTFSMAC_LOGW("%s: a late answer to the eject of the disk: %s", j->bsd, detail);
	else
		tell(j->bsd, j->label, true, j->report, ntfsmac_eject_answer(j->answer), detail);
	j->told = true;
	job_drop(j);
}

static void limit_run(void *arg)
{
	eject_job *j = arg;

	if (!j->told)
		tell(j->bsd, j->label, true, j->report, NTFSMAC_EJECT_NO_ANSWER, "");
	j->told = true;
	job_drop(j);
}

/* On the queue of Disk Arbitration. */
static void answer_cb(uint32_t dareturn, void *ctx)
{
	eject_job *j = ctx;

	j->answer = dareturn;
	dispatch_async_f(j->q, j, answer_run);
}

void ntfsmac_eject_run(void *queue, const ntfsmac_eject_run_in *in, const ntfsmac_eject_ops *ops)
{
	char about[32];
	ntfsmac_eject_why why = ntfsmac_eject_decide(in->bsd, in->media_path, in->clean, ops, about);
	eject_job *j;

	if (why != NTFSMAC_EJECT_OK) {
		tell(in->bsd, in->label, in->clean, in->report, why, about);
		return;
	}
	j = calloc(1, sizeof *j);
	if (j != NULL) {
		j->q = queue;
		snprintf(j->bsd, sizeof j->bsd, "%s", in->bsd);
		snprintf(j->label, sizeof j->label, "%s", in->label);
		j->report = in->report;
		j->refs = 2;
		NTFSMAC_LOGI("%s: the volume was ejected: macOS is asked to eject the disk", in->bsd);
	}
	if (j == NULL || ops->eject(ops->ctx, in->bsd, answer_cb, j) != NTFSMAC_DMN_OK) {
		free(j);
		tell(in->bsd, in->label, true, in->report, NTFSMAC_EJECT_REFUSED, "macOS could not be asked");
		return;
	}
	dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, (int64_t)in->limit_ms * (int64_t)NSEC_PER_MSEC), queue, j,
			 limit_run);
}

#else

typedef int eject_run_not_on_this_host; /* an empty file is not C */

#endif

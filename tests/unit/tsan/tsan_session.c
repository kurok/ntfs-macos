/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-TSAN-03 (T-M4-14): the session module and the privileged operations on shared state.
 *
 * NSES "volume queue" threads, one per serial, run whole sessions with ntfsmac_session_begin(),
 * _note_write_error() and _end() on one shared journal, with a fake system (nothing shared but
 * the journal). While they run, NPRIV threads send journal_clear and repair requests for the
 * same serials through ntfsmac_priv_journal_clear() and ntfsmac_priv_repair(), and one
 * thread runs ntfsmac_session_decide() the way an attach would. The registry fact "a live
 * session owns this entry" is an atomic per serial, set before begin() and cleared after end(),
 * as the daemon's registry marks a volume Mounting before the session starts.
 *
 * Invariants: a session that was live is never robbed of its entry (a clean end always removes
 * it); every reply is one line; the journal is whole at the end. Run with the `tsan` preset for
 * the race check; it also runs as a plain concurrency test in the other builds.
 *
 * U-TSAN-04 (T-M7-28), in the same program: the daemon's stop order. A stub Disk Arbitration
 * object (its own mutex and a "destroyed" flag) sits behind ntfsmac_session_sys.describe. One
 * thread, the volume queue, runs ntfsmac_session_begin() in a loop and checks the stopping flag
 * before each one, as attach_run() does before jq_begin; another runs ntfsmac_daemon_stop_order()
 * (the helper that on_term() calls) with stub steps: "settle" waits for the loop as stop_all()
 * waits for the volume queues, "stop Disk Arbitration" destroys the stub. Asserted: the stub is
 * never described after it was destroyed, the steps ran in the order of stop_order.h, a settle that
 * hit its bound keeps the stub alive, and TSan is silent. The negative control runs the same steps
 * in the old order of on_term() (Disk Arbitration first) and must see a describe of the destroyed
 * stub.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "check.h"
#include "internal.h"
#include "ntfsmac/ctl_proto.h"
#include "da_guard.h"
#include "stop_order.h"

#define NSES 4
#define NPRIV 2
#define ROUNDS 150
#define BASE UINT64_C(0xAB00000000000000)

static ntfsmac_journal *g_j;
static atomic_int g_live[NSES]; /* the registry: a session of serial BASE+i is Mounting or Mounted */
static atomic_int g_cleared_live;
static atomic_int g_priv_ok, g_priv_refused;
static atomic_int g_stop;

/* ---------------- fake session system (per thread) ---------------- */

typedef struct tctx {
	unsigned idx;
	int open_fds;
	uint64_t seq;
	uint64_t clock;
} tctx;

static int s_open(void *c, const char *bsd, bool w)
{
	tctx *t = c;

	(void)bsd;
	(void)w;
	t->open_fds++;
	return 10 + t->open_fds;
}

static void s_close(void *c, int fd)
{
	tctx *t = c;

	(void)fd;
	t->open_fds--;
}

static int s_id(void *c, int fd, ntfsmac_dev_id *out)
{
	(void)c;
	(void)fd;
	out->a = 1;
	out->b = 1;
	return 0;
}

static int s_block(void *c, int fd, uint8_t *buf)
{
	(void)c;
	(void)fd;
	memset(buf, 0x5A, NTFSMAC_BLOCK0_BYTES);
	return 0;
}

static int s_flags(void *c, int fd)
{
	(void)c;
	(void)fd;
	return 0;
}

static ntfsmac_dmn_status s_describe(void *c, const char *bsd, ntfsmac_disk_info *out)
{
	(void)c;
	memset(out, 0, sizeof *out);
	snprintf(out->bsd_name, sizeof out->bsd_name, "%s", bsd);
	snprintf(out->media_path, sizeof out->media_path, "P");
	return NTFSMAC_DMN_OK;
}

static ntfsmac_dmn_status s_volmark(void *c, const ntfsmac_volmark_run *r, ntfsmac_volmark_op op,
				    int *exit_code)
{
	(void)c;
	(void)r;
	(void)op;
	*exit_code = 0;
	return NTFSMAC_DMN_OK;
}

static ntfsmac_dmn_status s_sync(void *c, int fd, bool *flush_ok)
{
	(void)c;
	(void)fd;
	*flush_ok = true;
	return NTFSMAC_DMN_OK;
}

/*
 * One second per call: a tombstone is named by the second (section 3.5), so two removals of the
 * same serial inside one second would collide and the second entry would stay. The fake clock
 * never repeats a second for one thread.
 */
static int64_t s_now(void *c)
{
	tctx *t = c;

	return (int64_t)1700000000 + (int64_t)t->idx * 100000 + (int64_t)++t->clock;
}

/* The session id says whose it is: (index + 1) in the high half. */
static uint64_t s_sid(void *c)
{
	tctx *t = c;

	return ((uint64_t)(t->idx + 1) << 32) | ++t->seq;
}

static ntfsmac_probe_verdict verdict_for(unsigned i)
{
	ntfsmac_probe_verdict v;

	memset(&v, 0, sizeof v);
	v.is_ntfs = true;
	v.has_ntfs_version = true;
	v.ntfs_version_major = 3;
	v.ntfs_version_minor = 1;
	v.serial = BASE + i;
	v.total_sectors = 4096;
	v.cluster_size = 4096;
	v.sector_size = 512;
	v.logfile = NTFSMAC_PROBE_LOGFILE_CLEAN;
	v.has_logfile_lsn = true;
	v.logfile_lsn = 100;
	v.hiberfile = NTFSMAC_PROBE_HIBERFILE_ABSENT;
	v.state = NTFSMAC_PROBE_STATE_CLEAN;
	snprintf(v.label, sizeof v.label, "V%u", i);
	v.label_len = strlen(v.label);
	return v;
}

static void *session_main(void *arg)
{
	tctx t;
	ntfsmac_session_sys sys;
	ntfsmac_session_config cfg;
	unsigned r;

	memset(&t, 0, sizeof t);
	t.idx = (unsigned)(uintptr_t)arg;
	memset(&sys, 0, sizeof sys);
	sys.ctx = &t;
	sys.open_device = s_open;
	sys.close_fd = s_close;
	sys.dev_identity = s_id;
	sys.read_block0 = s_block;
	sys.reset_flags = s_flags;
	sys.describe = s_describe;
	sys.volmark = s_volmark;
	sys.sync_device = s_sync;
	sys.now = s_now;
	sys.new_session_id = s_sid;
	memset(&cfg, 0, sizeof cfg);

	for (r = 0; r < ROUNDS; r++) {
		ntfsmac_probe_verdict v = verdict_for(t.idx);
		ntfsmac_session_decision d;
		ntfsmac_session_begin_in in;
		ntfsmac_session *s = NULL;
		ntfsmac_session_start res;
		ntfsmac_session_end_result er;
		ntfsmac_errwatch w;
		ntfsmac_dmn_status st;
		static const char *const good = "S rw\nU 0\n";
		static const char *const bad = "S rw\nE write 5\nU 1\n";
		bool want_error = (r % 3) == 1;

		/* the registry marks the volume before the session starts */
		atomic_store(&g_live[t.idx], 1);
		CHECK(ntfsmac_session_decide(&cfg, g_j, &v, true, false, s_now(&t), NULL, NULL, &d) ==
		      NTFSMAC_DMN_OK);
		if (d.policy.decision != NTFSMAC_POLICY_RW) {
			/* an entry is there (an unclean end of an earlier round, not yet cleared) */
			atomic_store(&g_live[t.idx], 0);
			usleep(200);
			continue;
		}
		memset(&in, 0, sizeof in);
		in.bsd = "disk4s1";
		in.verdict = &v;
		in.decision = NTFSMAC_POLICY_RW;
		in.probe_fd = s_open(&t, "disk4s1", false);
		memset(in.block0, 0x5A, sizeof in.block0);
		snprintf(in.media_path, sizeof in.media_path, "P");
		st = ntfsmac_session_begin(&sys, &cfg, g_j, &in, &s, &res);
		CHECK(st == NTFSMAC_DMN_OK && s != NULL && res.mode == NTFSMAC_VMODE_RW);
		if (s == NULL) {
			atomic_store(&g_live[t.idx], 0);
			continue;
		}
		if (want_error)
			CHECK(ntfsmac_session_note_write_error(s) == NTFSMAC_DMN_OK);
		usleep((useconds_t)(50 + (r % 7) * 30)); /* a session lasts a little */
		ntfsmac_errwatch_init(&w);
		ntfsmac_errwatch_feed(&w, want_error ? bad : good, strlen(want_error ? bad : good));
		ntfsmac_errwatch_eof(&w);
		CHECK(ntfsmac_session_end(s, &w, true, 0, false, &er) == NTFSMAC_DMN_OK);
		/*
		 * A live session is never robbed of its entry: if the proof held, the removal found
		 * the entry and the report is CLEAN. An unclean one leaves it for journal-clear.
		 */
		if (!want_error) {
			CHECK(er.report == NTFSMAC_SREPORT_CLEAN);
			if (er.report != NTFSMAC_SREPORT_CLEAN)
				atomic_fetch_add(&g_cleared_live, 1);
		} else {
			CHECK(er.report == NTFSMAC_SREPORT_UNCLEAN);
		}
		ntfsmac_session_free(s);
		CHECK(t.open_fds == 0);
		atomic_store(&g_live[t.idx], 0);
	}
	return NULL;
}

/* ---------------- fake privileged system ---------------- */

static bool p_volume(void *c, const char *bsd, ntfsmac_priv_volume *out)
{
	(void)c;
	(void)bsd;
	out->mounted = false;
	out->mounted_rw = false;
	return true;
}

static __thread unsigned t_serial_idx; /* the serial this thread's request is about */

static ntfsmac_dmn_status p_probe(void *c, const char *bsd, ntfsmac_probe_verdict *out,
				  ntfsmac_priv_bind *bind)
{
	(void)c;
	(void)bsd;
	bind->fd = -1;
	*out = verdict_for(t_serial_idx);
	return NTFSMAC_DMN_OK;
}

static bool p_live(void *c, uint64_t id)
{
	(void)c;
	if (id == 0)
		return false;
	return atomic_load(&g_live[(id >> 32) - 1]) != 0;
}

static ntfsmac_dmn_status p_clear(void *c, const char *bsd, const ntfsmac_probe_verdict *v,
				  ntfsmac_priv_bind *bind, int *ec)
{
	(void)c;
	(void)bsd;
	(void)v;
	(void)bind;
	*ec = 0;
	return NTFSMAC_DMN_OK;
}

static int64_t p_now(void *c)
{
	(void)c;
	return (int64_t)time(NULL);
}

static void *priv_main(void *arg)
{
	ntfsmac_priv_sys ps;
	ntfsmac_priv priv;
	ntfsmac_ctl_peer peer;
	unsigned who = (unsigned)(uintptr_t)arg, r;
	uint64_t rs = 0x9E3779B97F4A7C15ull * (who + 1);

	memset(&ps, 0, sizeof ps);
	ps.volume = p_volume;
	ps.probe_fresh = p_probe;
	ps.session_live = p_live;
	ps.clear_dirty = p_clear;
	ps.now = p_now;
	priv.sys = &ps;
	priv.journal = g_j;
	memset(&peer, 0, sizeof peer);
	peer.admin = true;

	for (r = 0; !atomic_load(&g_stop); r++) {
		char reply[NTFSMAC_CTL_REPLY_MIN * 2];
		char serial[16], label[16];
		ntfsmac_dmn_status st;

		rs = rs * 6364136223846793005ull + 1442695040888963407ull;
		t_serial_idx = (unsigned)((rs >> 33) % NSES);
		snprintf(label, sizeof label, "V%u", t_serial_idx);
		snprintf(serial, sizeof serial, "%08X", (unsigned)((BASE + t_serial_idx) & 0xFFFFFFFFu));
		if ((rs >> 20) % 3 == 0) {
			/* repair on a clean volume: refused by the gate, never writes */
			st = ntfsmac_priv_repair(&priv, &peer, "disk4s1", NTFSMAC_CTL_REPAIR_CLEAR_DIRTY, label,
						 serial, reply, sizeof reply);
			CHECK(st == NTFSMAC_DMN_E_DENIED);
		} else {
			st = ntfsmac_priv_journal_clear(&priv, &peer, "disk4s1", label, serial, reply,
							sizeof reply);
			if (getenv("TSAN_SES_DEBUG") != NULL && r < 400 && (r % 100) == 0)
				fprintf(stderr, "reply: %s\n", reply);
			if (st == NTFSMAC_DMN_OK)
				atomic_fetch_add(&g_priv_ok, 1);
			else
				atomic_fetch_add(&g_priv_refused, 1);
			CHECK(st == NTFSMAC_DMN_OK || st == NTFSMAC_DMN_E_DENIED || st == NTFSMAC_DMN_E_IO);
		}
		CHECK(strncmp(reply, "{\"ok\":", 6) == 0 && strchr(reply, '\n') == NULL);
		usleep(100);
	}
	return NULL;
}

static int list_cb(const ntfsmac_journal_entry *e, void *ctx)
{
	(void)ctx;
	CHECK(e->serial >= BASE && e->serial < BASE + NSES);
	return 0;
}

static void *reader_main(void *arg)
{
	(void)arg;
	while (!atomic_load(&g_stop)) {
		ntfsmac_journal_list_info info;

		CHECK(ntfsmac_journal_list_ex(g_j, 0, list_cb, NULL, &info) == NTFSMAC_JOURNAL_OK);
		CHECK(info.skipped == 0);
		usleep(300);
	}
	return NULL;
}

/* ---------------- U-TSAN-04: the stop order (T-M7-28) ---------------- */

#define STOP_IDX 50u /* the fake clock and session ids of the stop cases: apart from NSES threads */
#define STOP_SERIAL (BASE + 0x100u)
#define STOP_WARMUP 5u      /* describes before the stop starts, so the loop is really running */
#define STOP_LATE_MIN 3u    /* bounded case: describes after "stop Disk Arbitration" */
#define STOP_WAIT_MS 10000u /* any wait of the stub steps */

typedef struct stub_da {
	pthread_mutex_t mu;
	bool destroyed;
	unsigned described;      /* while alive */
	unsigned after_destroy;  /* a describe of the destroyed object: a use after free in the daemon */
	unsigned after_stop;     /* describes after step 4 was called (bounded case) */
	bool stop_called;
	bool journal_closed;          /* step 5 closed the (stub) journal */
	unsigned journal_after_close; /* a session ended on the closed journal: a use after free */
} stub_da;

typedef struct stop_case {
	stub_da da;
	atomic_int stopping;   /* the daemon's g_stopping */
	atomic_int loop_done;  /* the volume queue has ended */
	atomic_int release;    /* bounded case: the "attach past the bound" may end */
	bool bounded;          /* settle hits its bound: returns false at once */
	pthread_t loop;
	bool joined;
	char order[8];         /* the steps as they ran: S L V D J */
	unsigned nsteps;
	bool settled_seen;     /* what step 4 was told */
	bool journal_settled_seen; /* what step 5 was told */
	unsigned sessions;
} stop_case;

/* the fake clock of the stop loops goes on across the cases: a tombstone is named by the second */
static uint64_t g_stop_clock;

typedef struct stop_tctx {
	tctx t; /* first: the fake system's other functions take the context as a tctx */
	stop_case *sc;
} stop_tctx;

static bool sleep_until(bool (*cond)(stop_case *), stop_case *sc)
{
	unsigned waited;

	for (waited = 0; waited < STOP_WAIT_MS; waited++) {
		if (cond(sc))
			return true;
		usleep(1000);
	}
	return cond(sc);
}

static ntfsmac_dmn_status stub_describe(void *c, const char *bsd, ntfsmac_disk_info *out)
{
	stop_case *sc = ((stop_tctx *)c)->sc;
	bool dead;

	pthread_mutex_lock(&sc->da.mu);
	dead = sc->da.destroyed;
	if (dead)
		sc->da.after_destroy++;
	else
		sc->da.described++;
	if (sc->da.stop_called)
		sc->da.after_stop++;
	pthread_mutex_unlock(&sc->da.mu);
	if (dead)
		return NTFSMAC_DMN_E_STATE;
	return s_describe(c, bsd, out);
}

/* The volume queue: an attach checks the stopping flag before its session begins. */
static void *stop_loop_main(void *arg)
{
	stop_case *sc = arg;
	stop_tctx st;
	ntfsmac_session_sys sys;
	ntfsmac_session_config cfg;

	memset(&st, 0, sizeof st);
	st.t.idx = STOP_IDX;
	st.t.clock = g_stop_clock; /* the cases run one after the other */
	st.sc = sc;
	memset(&sys, 0, sizeof sys);
	sys.ctx = &st;
	sys.open_device = s_open;
	sys.close_fd = s_close;
	sys.dev_identity = s_id;
	sys.read_block0 = s_block;
	sys.reset_flags = s_flags;
	sys.describe = stub_describe;
	sys.volmark = s_volmark;
	sys.sync_device = s_sync;
	sys.now = s_now;
	sys.new_session_id = s_sid;
	memset(&cfg, 0, sizeof cfg);

	for (;;) {
		ntfsmac_probe_verdict v = verdict_for(0);
		ntfsmac_session_begin_in in;
		ntfsmac_session *s = NULL;
		ntfsmac_session_start res;
		ntfsmac_session_end_result er;
		ntfsmac_errwatch w;
		static const char *const good = "S rw\nU 0\n";

		/* the bounded case is an attach that runs past the bound of stop_all() */
		if (sc->bounded ? atomic_load(&sc->release) != 0 : atomic_load(&sc->stopping) != 0)
			break;
		v.serial = STOP_SERIAL;
		memset(&in, 0, sizeof in);
		in.bsd = "disk5s1";
		in.verdict = &v;
		in.decision = NTFSMAC_POLICY_RW;
		in.probe_fd = s_open(&st, "disk5s1", false);
		memset(in.block0, 0x5A, sizeof in.block0);
		snprintf(in.media_path, sizeof in.media_path, "P");
		if (ntfsmac_session_begin(&sys, &cfg, g_j, &in, &s, &res) != NTFSMAC_DMN_OK || s == NULL)
			continue; /* a refused binding closed the descriptor */
		ntfsmac_errwatch_init(&w);
		ntfsmac_errwatch_feed(&w, good, strlen(good));
		ntfsmac_errwatch_eof(&w);
		(void)ntfsmac_session_end(s, &w, true, 0, false, &er);
		ntfsmac_session_free(s);
		pthread_mutex_lock(&sc->da.mu);
		if (sc->da.journal_closed)
			sc->da.journal_after_close++;
		pthread_mutex_unlock(&sc->da.mu);
		sc->sessions++; /* this thread only; read after the join */
	}
	g_stop_clock = st.t.clock; /* read by the next case's loop, created after this one's join */
	atomic_store(&sc->loop_done, 1);
	return NULL;
}

static void stop_note(stop_case *sc, char step)
{
	if (sc->nsteps < sizeof sc->order - 1)
		sc->order[sc->nsteps++] = step;
}

static void st_stopping(void *c)
{
	stop_case *sc = c;

	stop_note(sc, 'S');
	atomic_store(&sc->stopping, 1);
}

static void st_listeners(void *c)
{
	stop_note(c, 'L');
}

static bool st_settle(void *c)
{
	stop_case *sc = c;

	stop_note(sc, 'V');
	if (sc->bounded)
		return false; /* the 50 s bound: the volume queue still runs */
	pthread_join(sc->loop, NULL);
	sc->joined = true;
	return true;
}

static bool loop_ended_or_late_use(stop_case *sc)
{
	bool r;

	pthread_mutex_lock(&sc->da.mu);
	r = sc->da.after_destroy > 0;
	pthread_mutex_unlock(&sc->da.mu);
	return r || atomic_load(&sc->loop_done) != 0;
}

/*
 * Destroy the stub, as ntfsmac_da_stop() frees the object, unless step 3 hit its bound (then the
 * daemon only quiesces it). After the destruction, wait until the loop has ended or used the
 * destroyed stub, so that a wrong order is seen every time, not only when the threads happen to
 * meet: in the right order the loop has ended before this step.
 */
static void st_da(void *c, bool settled)
{
	stop_case *sc = c;

	stop_note(sc, 'D');
	sc->settled_seen = settled;
	pthread_mutex_lock(&sc->da.mu);
	sc->da.stop_called = true;
	if (settled)
		sc->da.destroyed = true;
	pthread_mutex_unlock(&sc->da.mu);
	if (settled)
		(void)sleep_until(loop_ended_or_late_use, sc);
}

static bool st_journal_drain(void *c)
{
	(void)c;
	return true; /* the stub has no queue: nothing left to run */
}

/* Close the stub journal, as ntfsmac_journal_close() frees it. */
static void st_journal_close(void *c)
{
	stop_case *sc = c;

	pthread_mutex_lock(&sc->da.mu);
	sc->da.journal_closed = true;
	pthread_mutex_unlock(&sc->da.mu);
}

/* Step 5 as main.c's stop_journal() does it: through the rule of ntfsmac_stop_journal(). */
static void st_journal(void *c, bool settled)
{
	stop_case *sc = c;
	ntfsmac_stop_journal_ops jops = { c, st_journal_drain, st_journal_close };

	stop_note(sc, 'J');
	sc->journal_settled_seen = settled;
	(void)ntfsmac_stop_journal(settled, &jops);
}

/* ntfsmac_stop_journal() alone: the drain's answer and the settle decide about the close. */
typedef struct jrule {
	bool drain_ok;
	unsigned drains, closes;
} jrule;

static bool jr_drain(void *c)
{
	jrule *j = c;

	j->drains++;
	return j->drain_ok;
}

static void jr_close(void *c)
{
	((jrule *)c)->closes++;
}

static void stop_journal_rule(void)
{
	jrule j;
	ntfsmac_stop_journal_ops ops = { &j, jr_drain, jr_close };

	memset(&j, 0, sizeof j);
	j.drain_ok = true; /* settled, the queues ran dry: closed once */
	CHECK(ntfsmac_stop_journal(true, &ops) == NTFSMAC_STOP_JOURNAL_CLOSED);
	CHECK(j.drains == 1 && j.closes == 1);
	memset(&j, 0, sizeof j);
	j.drain_ok = false; /* settled, a queued job did not end in time: kept */
	CHECK(ntfsmac_stop_journal(true, &ops) == NTFSMAC_STOP_JOURNAL_KEPT_DRAIN);
	CHECK(j.drains == 1 && j.closes == 0);
	memset(&j, 0, sizeof j);
	j.drain_ok = true; /* not settled: kept, and nothing is drained */
	CHECK(ntfsmac_stop_journal(false, &ops) == NTFSMAC_STOP_JOURNAL_KEPT_UNSETTLED);
	CHECK(j.drains == 0 && j.closes == 0);
}

/* The order of on_term() before T-M7-28: Disk Arbitration first, the stopping flag with stop_all(). */
static void old_stop_order(const ntfsmac_stop_ops *ops)
{
	bool settled;

	ops->stop_listeners(ops->ctx);
	ops->stop_da(ops->ctx, true);
	ops->set_stopping(ops->ctx);
	settled = ops->settle_volumes(ops->ctx);
	(void)settled;
	ops->close_journal(ops->ctx, true); /* the old step closed the journal in every case */
}

typedef struct stop_run {
	stop_case *sc;
	bool old;
} stop_run;

static void *stop_main(void *arg)
{
	stop_run *r = arg;
	ntfsmac_stop_ops ops;

	memset(&ops, 0, sizeof ops);
	ops.ctx = r->sc;
	ops.set_stopping = st_stopping;
	ops.stop_listeners = st_listeners;
	ops.settle_volumes = st_settle;
	ops.stop_da = st_da;
	ops.close_journal = st_journal;
	if (r->old)
		old_stop_order(&ops);
	else
		ntfsmac_daemon_stop_order(&ops); /* the helper on_term() calls */
	return NULL;
}

static bool warmed_up(stop_case *sc)
{
	unsigned n;

	pthread_mutex_lock(&sc->da.mu);
	n = sc->da.described;
	pthread_mutex_unlock(&sc->da.mu);
	return n >= STOP_WARMUP;
}

static bool late_uses_done(stop_case *sc)
{
	unsigned n;

	pthread_mutex_lock(&sc->da.mu);
	n = sc->da.after_stop;
	pthread_mutex_unlock(&sc->da.mu);
	return n >= STOP_LATE_MIN;
}

/* One stop during a running loop; the stub's counts and the step order are left in `sc`. */
static void stop_case_run(stop_case *sc, bool old, bool bounded)
{
	stop_run r;
	pthread_t th;

	memset(sc, 0, sizeof *sc);
	pthread_mutex_init(&sc->da.mu, NULL);
	sc->bounded = bounded;
	CHECK(pthread_create(&sc->loop, NULL, stop_loop_main, sc) == 0);
	CHECK(sleep_until(warmed_up, sc));
	r.sc = sc;
	r.old = old;
	CHECK(pthread_create(&th, NULL, stop_main, &r) == 0);
	pthread_join(th, NULL);
	if (bounded) {
		/* the attach past the bound goes on using the object, which must still be valid */
		CHECK(sleep_until(late_uses_done, sc));
		atomic_store(&sc->release, 1);
	}
	if (!sc->joined)
		pthread_join(sc->loop, NULL);
	pthread_mutex_destroy(&sc->da.mu);
}

static void u_tsan_04(void)
{
	stop_case *sc = calloc(1, sizeof *sc);

	if (sc == NULL) {
		CHECK(sc != NULL);
		return;
	}
	stop_journal_rule(); /* step 5: close only when settled and drained */

	/* the order of the daemon: no describe after the destruction, the steps of stop_order.h */
	stop_case_run(sc, false, false);
	CHECK(strcmp(sc->order, "SLVDJ") == 0);
	CHECK(sc->settled_seen);
	CHECK(sc->journal_settled_seen);
	CHECK(sc->da.journal_closed);
	CHECK(sc->da.journal_after_close == 0);
	CHECK(sc->da.destroyed);
	CHECK(sc->da.after_destroy == 0);
	CHECK(sc->sessions > 0);
	printf("tsan_session: U-TSAN-04 stop order %s, %u describes before the stop step, %u after it\n",
	       sc->order, sc->da.described, sc->da.after_destroy);

	/* step 3 hit its bound: step 4 is told so and the object is not destroyed */
	stop_case_run(sc, false, true);
	CHECK(strcmp(sc->order, "SLVDJ") == 0);
	CHECK(!sc->settled_seen);
	CHECK(!sc->da.destroyed);
	CHECK(sc->da.after_destroy == 0);
	CHECK(sc->da.after_stop >= STOP_LATE_MIN);
	CHECK(!sc->journal_settled_seen);
	CHECK(!sc->da.journal_closed);         /* M2: the journal stays open for the late session */
	CHECK(sc->da.journal_after_close == 0);
	printf("tsan_session: U-TSAN-04 bounded settle: object %s, %u describes after the stop step\n",
	       sc->da.destroyed ? "DESTROYED" : "kept", sc->da.after_stop);

	/* negative control: the old order must be detected */
	stop_case_run(sc, true, false);
	CHECK(strcmp(sc->order, "SLVDJ") != 0);
	CHECK(sc->da.after_destroy > 0);
	printf("tsan_session: U-TSAN-04 negative control (old order %s): %u describes of the destroyed "
	       "object, detected %s\n",
	       sc->order, sc->da.after_destroy, sc->da.after_destroy > 0 ? "yes" : "NO");
	free(sc);
}

/* ---------------- U-TSAN-05: the hold of the Disk Arbitration object (T-M7-28) ---------------- */

#define G_HOLDERS 4u
#define G_SHORT_MS 200u /* a hold shorter than the close's wait */

typedef struct gstub {
	pthread_mutex_t mu;
	bool freed;
	bool quiesced;
	unsigned frees;
	unsigned uses;
	unsigned uses_after_free; /* a use of the freed object: what the guard must prevent */
} gstub;

static void g_use(gstub *o)
{
	pthread_mutex_lock(&o->mu);
	o->uses++;
	if (o->freed)
		o->uses_after_free++;
	pthread_mutex_unlock(&o->mu);
}

static void g_free_cb(void *ctx, void *obj)
{
	gstub *o = obj;

	(void)ctx;
	pthread_mutex_lock(&o->mu);
	o->freed = true;
	o->frees++;
	pthread_mutex_unlock(&o->mu);
}

static void g_quiesce_cb(void *ctx, void *obj)
{
	gstub *o = obj;

	(void)ctx;
	pthread_mutex_lock(&o->mu);
	o->quiesced = true;
	pthread_mutex_unlock(&o->mu);
}

static const ntfsmac_da_guard_ops g_gops = { NULL, g_free_cb, g_quiesce_cb };

typedef struct gcase {
	ntfsmac_da_guard g;
	gstub o;
	atomic_int held;    /* holders that hold the object now */
	atomic_int release; /* the long holder may drop */
	atomic_int stop;    /* the loop holders end */
	atomic_int got_null;
	unsigned hold_ms;   /* 0: hold until `release` */
} gcase;

static void gcase_init(gcase *c)
{
	ntfsmac_da_guard init = NTFSMAC_DA_GUARD_INIT;

	memset(c, 0, sizeof *c);
	c->g = init;
	pthread_mutex_init(&c->o.mu, NULL);
	ntfsmac_da_guard_set(&c->g, &c->o);
}

/* One hold: use the object every millisecond for hold_ms, or until released. */
static void *g_holder_main(void *arg)
{
	gcase *c = arg;
	gstub *o = ntfsmac_da_guard_hold(&c->g);
	unsigned t;

	if (o == NULL) {
		atomic_fetch_add(&c->got_null, 1);
		return NULL;
	}
	atomic_fetch_add(&c->held, 1);
	for (t = 0; c->hold_ms == 0 ? atomic_load(&c->release) == 0 : t < c->hold_ms; t++) {
		g_use(o);
		usleep(1000);
	}
	g_use(o);
	atomic_fetch_sub(&c->held, 1);
	ntfsmac_da_guard_drop(&c->g, o);
	return NULL;
}

/* Hold, use, drop in a loop, as the volume queues and the journal queue call into the object. */
static void *g_loop_main(void *arg)
{
	gcase *c = arg;

	while (atomic_load(&c->stop) == 0) {
		gstub *o = ntfsmac_da_guard_hold(&c->g);

		if (o == NULL) {
			atomic_fetch_add(&c->got_null, 1);
			usleep(100);
			continue;
		}
		g_use(o);
		usleep(50);
		g_use(o);
		ntfsmac_da_guard_drop(&c->g, o);
	}
	return NULL;
}

static bool g_wait_held(gcase *c, int n)
{
	unsigned i;

	for (i = 0; i < STOP_WAIT_MS && atomic_load(&c->held) < n; i++)
		usleep(1000);
	return atomic_load(&c->held) >= n;
}

static void u_tsan_05(void)
{
	gcase *c = calloc(1, sizeof *c);
	pthread_t th[G_HOLDERS];
	ntfsmac_da_guard_end end;
	unsigned i;

	if (c == NULL) {
		CHECK(c != NULL);
		return;
	}

	/* a: settled, no hold: freed once; a hold after the close gets NULL */
	gcase_init(c);
	end = ntfsmac_da_guard_close(&c->g, true, 2000u, &g_gops);
	CHECK(end == NTFSMAC_DAG_FREED);
	CHECK(c->o.frees == 1 && !c->o.quiesced);
	CHECK(ntfsmac_da_guard_hold(&c->g) == NULL);
	pthread_mutex_destroy(&c->o.mu);

	/* b: not settled, no hold: quiesced, never freed */
	gcase_init(c);
	end = ntfsmac_da_guard_close(&c->g, false, 2000u, &g_gops);
	CHECK(end == NTFSMAC_DAG_KEPT_UNSETTLED);
	CHECK(c->o.frees == 0 && c->o.quiesced);
	CHECK(ntfsmac_da_guard_hold(&c->g) == NULL);
	pthread_mutex_destroy(&c->o.mu);

	/* c: a short hold in flight: the close waits for it, then frees; no use after the free */
	gcase_init(c);
	c->hold_ms = G_SHORT_MS;
	CHECK(pthread_create(&th[0], NULL, g_holder_main, c) == 0);
	CHECK(g_wait_held(c, 1));
	end = ntfsmac_da_guard_close(&c->g, true, 2000u, &g_gops);
	pthread_join(th[0], NULL);
	CHECK(end == NTFSMAC_DAG_FREED);
	CHECK(c->o.frees == 1 && c->o.uses_after_free == 0 && c->o.uses > G_SHORT_MS / 2u);
	pthread_mutex_destroy(&c->o.mu);

	/* d: a hold still in flight after the wait: quiesced only, the holder goes on safely */
	gcase_init(c);
	c->hold_ms = 0;
	CHECK(pthread_create(&th[0], NULL, g_holder_main, c) == 0);
	CHECK(g_wait_held(c, 1));
	end = ntfsmac_da_guard_close(&c->g, true, 100u, &g_gops);
	CHECK(end == NTFSMAC_DAG_KEPT_BUSY);
	CHECK(c->o.frees == 0 && c->o.quiesced);
	CHECK(ntfsmac_da_guard_hold(&c->g) == NULL); /* a late hold gets NULL */
	usleep(20000);                                /* the holder uses the object after the close */
	atomic_store(&c->release, 1);
	pthread_join(th[0], NULL);
	CHECK(c->o.uses_after_free == 0 && c->o.frees == 0);
	pthread_mutex_destroy(&c->o.mu);

	/* e: holders in a loop while the guard closes: free only after the last drop, then NULL */
	gcase_init(c);
	for (i = 0; i < G_HOLDERS; i++)
		CHECK(pthread_create(&th[i], NULL, g_loop_main, c) == 0);
	usleep(20000);
	end = ntfsmac_da_guard_close(&c->g, true, 2000u, &g_gops);
	CHECK(end == NTFSMAC_DAG_FREED);
	usleep(20000);
	atomic_store(&c->stop, 1);
	for (i = 0; i < G_HOLDERS; i++)
		pthread_join(th[i], NULL);
	CHECK(c->o.frees == 1 && c->o.uses_after_free == 0 && atomic_load(&c->got_null) > 0);
	printf("tsan_session: U-TSAN-05 guard: %u uses, %u after the free, %d holds refused after the close\n",
	       c->o.uses, c->o.uses_after_free, atomic_load(&c->got_null));
	pthread_mutex_destroy(&c->o.mu);

	/*
	 * Negative control: the object freed at the stop with no guard (on_term() before T-M7-28 freed
	 * it at once) while a hold is in flight. The stub must see the holder use the freed object.
	 */
	gcase_init(c);
	c->hold_ms = 0;
	CHECK(pthread_create(&th[0], NULL, g_holder_main, c) == 0);
	CHECK(g_wait_held(c, 1));
	g_gops.free_obj(g_gops.ctx, &c->o);
	usleep(20000);
	atomic_store(&c->release, 1);
	pthread_join(th[0], NULL);
	CHECK(c->o.uses_after_free > 0);
	printf("tsan_session: U-TSAN-05 negative control (free without the guard): %u uses after the free, "
	       "detected %s\n",
	       c->o.uses_after_free, c->o.uses_after_free > 0 ? "yes" : "NO");
	pthread_mutex_destroy(&c->o.mu);
	free(c);
}

int main(void)
{
	const char *t = getenv("TMPDIR");
	char dir[160], jdir[200], cmd[400];
	pthread_t ses[NSES], pv[NPRIV], rd;
	unsigned i;

	snprintf(dir, sizeof dir, "%s%sntfsmac-tsan-ses-XXXXXX", t != NULL ? t : "/tmp",
		 (t != NULL && t[strlen(t) - 1] == '/') ? "" : "/");
	CHECK(mkdtemp(dir) != NULL);
	snprintf(jdir, sizeof jdir, "%s/j", dir);
	CHECK(ntfsmac_journal_open(jdir, &g_j) == NTFSMAC_JOURNAL_OK);

	CHECK(pthread_create(&rd, NULL, reader_main, NULL) == 0);
	for (i = 0; i < NSES; i++)
		CHECK(pthread_create(&ses[i], NULL, session_main, (void *)(uintptr_t)i) == 0);
	for (i = 0; i < NPRIV; i++)
		CHECK(pthread_create(&pv[i], NULL, priv_main, (void *)(uintptr_t)i) == 0);
	for (i = 0; i < NSES; i++)
		pthread_join(ses[i], NULL);
	atomic_store(&g_stop, 1); /* the privileged requests and the reader run while sessions do */
	for (i = 0; i < NPRIV; i++)
		pthread_join(pv[i], NULL);
	pthread_join(rd, NULL);

	CHECK(atomic_load(&g_cleared_live) == 0);
	u_tsan_04(); /* on the same journal, after U-TSAN-03 */
	u_tsan_05();
	{
		ntfsmac_journal_list_info info;

		CHECK(ntfsmac_journal_list_ex(g_j, 0, list_cb, NULL, &info) == NTFSMAC_JOURNAL_OK);
		CHECK(info.skipped == 0);
	}
	ntfsmac_journal_close(g_j);
	printf("tsan_session: journal-clear reached %d, refused %d, live sessions robbed %d\n",
	       atomic_load(&g_priv_ok), atomic_load(&g_priv_refused), atomic_load(&g_cleared_live));
	snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir); /* our own temporary directory */
	if (system(cmd) != 0)
		fprintf(stderr, "cleanup failed\n");
	return g_failures == 0 ? 0 : 1;
}

/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-DMN-CLM-01..09 (T-M7-11), 10 (T-M7-30), 11 (T-M7-33), 16 and 17 (T-M7-88): the attach decision about another driver's mount (claim.c) with a
 * fake Disk Arbitration layer. The fake keeps the dissent table of da.c (a BSD name with the flag
 * "a mount was refused"), whether some driver has the disk mounted, and counts the unmounts and
 * the mounts it was asked for. Each case runs the steps of attach_run() in main.c: the dissent of
 * disk_appeared, ntfsmac_claim_take() before the probe, the state the attach ends in, and
 * ntfsmac_claim_finish() at its end.
 */
#include <pthread.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "check.h"
#include "da_filter.h"
#include "internal.h"
#include "unreaped.h"

#define BSD "disk4s1"

typedef struct fake_da {
	ntfsmac_da_table dissent; /* flag: a mount was refused (on_approval) */
	bool mounted;             /* DAVolumePath present */
	bool unmount_busy;        /* DADiskUnmount fails */
	unsigned unmounts, mounts;
} fake_da;

static ntfsmac_dmn_status f_unmount(void *ctx, const char *bsd)
{
	fake_da *f = ctx;

	(void)bsd;
	f->unmounts++;
	if (!f->mounted)
		return NTFSMAC_DMN_E_STATE;
	if (f->unmount_busy)
		return NTFSMAC_DMN_E_BUSY;
	f->mounted = false;
	return NTFSMAC_DMN_OK;
}

/* ntfsmac_da_release(): drop the name; mount when a mount was refused or when asked to. */
static ntfsmac_dmn_status f_release(void *ctx, const char *bsd, bool mount_again)
{
	fake_da *f = ctx;
	bool refused = false;

	if (!ntfsmac_da_table_remove(&f->dissent, bsd, &refused))
		refused = false;
	if (refused || mount_again) {
		f->mounts++;
		f->mounted = true;
	}
	return NTFSMAC_DMN_OK;
}

static void fake_init(fake_da *f, ntfsmac_claim_ops *ops, bool mounted, bool hot_plug)
{
	memset(f, 0, sizeof *f);
	ntfsmac_da_table_init(&f->dissent);
	f->mounted = mounted;
	/* disk_appeared: the dissent is given from inside the callback */
	CHECK(ntfsmac_da_table_add(&f->dissent, BSD));
	/* a hot plug: the system's mount came after the dissent and was refused */
	if (hot_plug)
		CHECK(ntfsmac_da_table_set_flag(&f->dissent, BSD, true));
	ops->ctx = f;
	ops->unmount = f_unmount;
	ops->release = f_release;
}

/* U-DMN-CLM-01: the kind of Disk Arbitration, classified. */
static void test_classify(void)
{
	CHECK_EQ_INT(ntfsmac_kind_classify(NULL), NTFSMAC_KIND_UNKNOWN);
	CHECK_EQ_INT(ntfsmac_kind_classify(""), NTFSMAC_KIND_UNKNOWN);
	CHECK_EQ_INT(ntfsmac_kind_classify("ntfs"), NTFSMAC_KIND_NTFS);
	CHECK_EQ_INT(ntfsmac_kind_classify("ntfs3g"), NTFSMAC_KIND_OTHER_NTFS);
	CHECK_EQ_INT(ntfsmac_kind_classify("ufsd_NTFS"), NTFSMAC_KIND_OTHER_NTFS);
	CHECK_EQ_INT(ntfsmac_kind_classify("tuxera_ntfs"), NTFSMAC_KIND_OTHER_NTFS);
	CHECK_EQ_INT(ntfsmac_kind_classify("exfat"), NTFSMAC_KIND_NOT_NTFS);
	CHECK_EQ_INT(ntfsmac_kind_classify("msdos"), NTFSMAC_KIND_NOT_NTFS);
	CHECK_EQ_INT(ntfsmac_kind_classify("apfs"), NTFSMAC_KIND_NOT_NTFS);
	CHECK_EQ_INT(ntfsmac_kind_classify("hfs"), NTFSMAC_KIND_NOT_NTFS);
	CHECK_EQ_INT(ntfsmac_kind_classify("nfts"), NTFSMAC_KIND_NOT_NTFS);
	/* review: UNKNOWN is only "no kind"; a kind that could not be kept is left alone */
	CHECK_EQ_INT(ntfsmac_kind_classify(NTFSMAC_DA_KIND_UNREADABLE), NTFSMAC_KIND_OTHER);
	CHECK_EQ_INT(ntfsmac_kind_classify("ufsd_ntfs"), NTFSMAC_KIND_OTHER_NTFS);
	CHECK_EQ_INT(ntfsmac_kind_classify("com.paragon-software.filesystems.ntfs"), NTFSMAC_KIND_OTHER_NTFS);
	CHECK_EQ_INT(ntfsmac_kind_classify("com.apple.fskit.exfat"), NTFSMAC_KIND_NOT_NTFS);
}

/* U-DMN-CLM-07: Disk Arbitration's kind, as da.c keeps it, then classified. */
static void test_kind_from_da(void)
{
	static const struct {
		const char *raw;
		bool present;
		const char *kept;
		ntfsmac_kind_class cls;
	} c[] = {
		{ NULL, false, "", NTFSMAC_KIND_UNKNOWN },
		{ "", true, "", NTFSMAC_KIND_UNKNOWN },
		{ NULL, true, "?", NTFSMAC_KIND_OTHER },      /* not a string */
		{ "ntfs", true, "ntfs", NTFSMAC_KIND_NTFS },  /* Apple (U18) */
		{ "ufsd_NTFS", true, "ufsd_ntfs", NTFSMAC_KIND_OTHER_NTFS }, /* Paragon: never unmounted */
		{ "com.apple.fskit.exfat", true, "com.apple.fskit.exfat", NTFSMAC_KIND_NOT_NTFS },
		{ "com.example.fskit.NTFS", true, "com.example.fskit.ntfs", NTFSMAC_KIND_OTHER_NTFS },
		{ "a-kind-name-that-is-far-longer-than-the-sixty-four-bytes-we-keep-for-it", true, "?",
		  NTFSMAC_KIND_OTHER },
		{ "ex fat", true, "?", NTFSMAC_KIND_OTHER },
		{ "MSDOS", true, "msdos", NTFSMAC_KIND_NOT_NTFS },
	};
	size_t i;

	for (i = 0; i < sizeof c / sizeof c[0]; i++) {
		char out[NTFSMAC_DISK_KIND_SIZE];
		fake_da f;
		ntfsmac_claim_ops ops;
		bool took = true;

		ntfsmac_da_kind_normalize(c[i].raw, c[i].present, out, sizeof out);
		CHECK(strcmp(out, c[i].kept) == 0);
		CHECK_EQ_INT(ntfsmac_kind_classify(out), c[i].cls);
		/* mounted with that kind: only Apple's kind and "no kind" are unmounted */
		fake_init(&f, &ops, true, false);
		(void)ntfsmac_claim_take(&ops, BSD, true, out, &took);
		CHECK_EQ_INT(f.unmounts, (c[i].cls == NTFSMAC_KIND_NTFS || c[i].cls == NTFSMAC_KIND_UNKNOWN) ? 1 : 0);
	}
	/* the record keeps a long kind as unreadable, never as "none" */
	{
		ntfsmac_volrec r;
		char longk[200];

		memset(&r, 0, sizeof r);
		memset(longk, 'x', sizeof longk - 1);
		longk[sizeof longk - 1] = '\0';
		ntfsmac_volrec_set_kind(&r, longk);
		CHECK(strcmp(r.kind, NTFSMAC_DA_KIND_UNREADABLE) == 0);
		ntfsmac_volrec_set_kind(&r, "exfat");
		CHECK(strcmp(r.kind, "exfat") == 0);
		ntfsmac_volrec_reset(&r);
		CHECK(r.kind[0] == '\0');
	}
}

/*
 * U-DMN-CLM-08: a failed spawn or mode mismatch whose clean-up did not prove the device free (a
 * mount of ours or a holder is left): the dissent stays and nothing is mounted by the system,
 * whatever was taken before. Proven free: released, and the removed mount asked for again.
 */
static void test_device_not_free(void)
{
	fake_da f;
	ntfsmac_claim_ops ops;
	bool took = false;

	fake_init(&f, &ops, true, false);
	CHECK_EQ_INT(ntfsmac_claim_take(&ops, BSD, true, "ntfs", &took), NTFSMAC_CLAIM_FREE);
	CHECK(took);
	CHECK(!ntfsmac_claim_finish(&ops, BSD, NTFSMAC_VOL_FAILED, took, false));
	CHECK(ntfsmac_da_table_contains(&f.dissent, BSD));
	CHECK_EQ_INT(f.mounts, 0);
	/* a hot plug (a refused system mount), not free: still no mount */
	fake_init(&f, &ops, false, true);
	CHECK(!ntfsmac_claim_finish(&ops, BSD, NTFSMAC_VOL_FAILED, false, false));
	CHECK_EQ_INT(f.mounts, 0);
	CHECK(ntfsmac_da_table_contains(&f.dissent, BSD));
	/* free: released and mounted again */
	CHECK(ntfsmac_claim_finish(&ops, BSD, NTFSMAC_VOL_FAILED, false, true));
	CHECK_EQ_INT(f.mounts, 1);
	CHECK(!ntfsmac_da_table_contains(&f.dissent, BSD));
}

/*
 * U-DMN-CLM-09: the device busy state is sticky. A clean-up that did not prove the device free
 * keeps it busy for every later attach of the same disk, also one that ends before a worker
 * starts (its own proof is "free"), so the dissent stays and the system is never asked to mount;
 * a later device check that returns OK with no mount left, or the disk going, clears it. A check
 * that knows no device (E_STATE) changes nothing.
 */
static void test_device_busy_sticky(void)
{
	fake_da f;
	ntfsmac_claim_ops ops;
	bool busy = false, took = false;

	fake_init(&f, &ops, true, false);
	CHECK_EQ_INT(ntfsmac_claim_take(&ops, BSD, true, "ntfs", &took), NTFSMAC_CLAIM_FREE);
	/* attach 1: the worker failed and a process still holds the device */
	ntfsmac_devbusy_note(&busy, NTFSMAC_DMN_E_BUSY, false);
	CHECK(busy);
	CHECK(!ntfsmac_claim_finish(&ops, BSD, NTFSMAC_VOL_FAILED, took,
				    ntfsmac_devbusy_free(busy, false)));
	/* attach 2 ends early (no console user, or ignored by state): its own proof says free */
	CHECK(!ntfsmac_devbusy_free(busy, true));
	CHECK(!ntfsmac_claim_finish(&ops, BSD, NTFSMAC_VOL_FAILED, false, ntfsmac_devbusy_free(busy, true)));
	CHECK(ntfsmac_da_table_contains(&f.dissent, BSD));
	CHECK_EQ_INT(f.mounts, 0);
	/* no device known: still busy */
	ntfsmac_devbusy_note(&busy, NTFSMAC_DMN_E_STATE, false);
	CHECK(busy);
	/* a check OK but our mount is still there: busy */
	ntfsmac_devbusy_note(&busy, NTFSMAC_DMN_OK, true);
	CHECK(busy);
	/* a later check returns OK, nothing mounted: free; the removed mount is asked for again */
	ntfsmac_devbusy_note(&busy, NTFSMAC_DMN_OK, false);
	CHECK(!busy);
	CHECK(ntfsmac_claim_finish(&ops, BSD, NTFSMAC_VOL_FAILED, took, ntfsmac_devbusy_free(busy, true)));
	CHECK_EQ_INT(f.mounts, 1);
	/* the disk going clears it too */
	ntfsmac_devbusy_note(&busy, NTFSMAC_DMN_E_IO, false);
	CHECK(busy);
	ntfsmac_devbusy_reset(&busy);
	CHECK(!busy && ntfsmac_devbusy_free(busy, true));
	ntfsmac_devbusy_note(NULL, NTFSMAC_DMN_E_IO, true); /* no crash */
	ntfsmac_devbusy_reset(NULL);
}

/*
 * U-DMN-CLM-10 (T-M7-30): a volmark that was killed and not reaped (the session result says
 * `device_held`) keeps the claim. The steps are the helper calls of main.c: attach_run() turns a
 * refused session with the flag into `volmark_held` and a "not free" attach end; attach_finish()
 * combines the sticky states with ntfsmac_claim_device_free(). The flag is not cleared by a device
 * check that answers OK (it cannot see a volmark of user `nobody`), nor by a later attach that ends
 * early; only the reset for a gone disk clears it.
 */
static void test_volmark_held(void)
{
	fake_da f;
	ntfsmac_claim_ops ops;
	ntfsmac_session_start st;
	ntfsmac_session_end_result er;
	bool busy = false, vm_held = false, took = false, device_free;

	/* the pure answers */
	memset(&st, 0, sizeof st);
	CHECK(ntfsmac_session_device_free(&st));
	st.device_held = true;
	CHECK(!ntfsmac_session_device_free(&st));
	CHECK(!ntfsmac_session_device_free(NULL));
	memset(&er, 0, sizeof er);
	er.report = NTFSMAC_SREPORT_CLEAR_FAILED;
	CHECK(ntfsmac_session_end_device_free(&er));
	er.device_held = true;
	CHECK(!ntfsmac_session_end_device_free(&er));
	CHECK(!ntfsmac_session_end_device_free(NULL));
	CHECK(ntfsmac_claim_device_free(false, false, true));
	CHECK(!ntfsmac_claim_device_free(false, true, true));
	CHECK(!ntfsmac_claim_device_free(true, false, true));
	CHECK(!ntfsmac_claim_device_free(false, false, false));

	/* attach 1: Apple's mount is removed, then `volmark set` is killed and not reaped */
	fake_init(&f, &ops, true, false);
	CHECK_EQ_INT(ntfsmac_claim_take(&ops, BSD, true, "ntfs", &took), NTFSMAC_CLAIM_FREE);
	CHECK(took);
	memset(&st, 0, sizeof st);
	st.failed = NTFSMAC_VREASON_SPAWN;
	st.device_held = true;
	device_free = true; /* no worker was started: before T-M7-30 this attach counted as free */
	if (!ntfsmac_session_device_free(&st)) {
		vm_held = true;
		device_free = false;
	}
	CHECK(vm_held);
	CHECK(!ntfsmac_claim_finish(&ops, BSD, NTFSMAC_VOL_FAILED, took,
				    ntfsmac_claim_device_free(busy, vm_held, device_free)));
	CHECK(ntfsmac_da_table_contains(&f.dissent, BSD));
	CHECK_EQ_INT(f.mounts, 0);
	/* attach 2 ends early (refused while the volmark may hold the device): still held */
	CHECK(!ntfsmac_claim_finish(&ops, BSD, NTFSMAC_VOL_FAILED, false,
				    ntfsmac_claim_device_free(busy, vm_held, true)));
	CHECK(ntfsmac_da_table_contains(&f.dissent, BSD));
	CHECK_EQ_INT(f.mounts, 0);
	/* a device check that answers OK does not see the volmark: still held */
	ntfsmac_devbusy_note(&busy, NTFSMAC_DMN_OK, false);
	CHECK(!busy);
	CHECK(!ntfsmac_claim_finish(&ops, BSD, NTFSMAC_VOL_FAILED, false,
				    ntfsmac_claim_device_free(busy, vm_held, true)));
	CHECK(ntfsmac_da_table_contains(&f.dissent, BSD));
	CHECK_EQ_INT(f.mounts, 0);
	/* the end of a session whose `volmark clear` was not reaped holds it the same way */
	vm_held = false;
	memset(&er, 0, sizeof er);
	er.report = NTFSMAC_SREPORT_CLEAR_FAILED;
	er.device_held = true;
	if (!ntfsmac_session_end_device_free(&er))
		vm_held = true;
	CHECK(!ntfsmac_claim_finish(&ops, BSD, NTFSMAC_VOL_FAILED, false,
				    ntfsmac_claim_device_free(busy, vm_held, true)));
	CHECK(ntfsmac_da_table_contains(&f.dissent, BSD));
	/* the disk goes (reset, as main.c does with ntfsmac_devbusy_reset()): released again */
	ntfsmac_devbusy_reset(&busy);
	vm_held = false;
	CHECK(ntfsmac_claim_finish(&ops, BSD, NTFSMAC_VOL_FAILED, took,
				   ntfsmac_claim_device_free(busy, vm_held, true)));
	CHECK(!ntfsmac_da_table_contains(&f.dissent, BSD));
	CHECK_EQ_INT(f.mounts, 1);
}

/*
 * attach_finish() of main.c: the end works on a copy of the record's `keep`, and the merge says what the
 * record has afterwards. `asked`: a `mount` request came between the copy and the merge (op_mount_held()).
 */
static bool attach_end(const ntfsmac_claim_ops *ops, ntfsmac_vol_state end, bool took, bool device_free,
		       ntfsmac_claim_keep *rec, bool asked)
{
	ntfsmac_claim_keep copy = *rec;
	bool released = ntfsmac_claim_end(ops, BSD, end, took || copy.we_unmounted, device_free, &copy);

	if (asked)
		rec->busy = false;
	*rec = ntfsmac_claim_keep_merge(*rec, copy, !asked, released);
	return released;
}

static void *other_thread(void *p)
{
	*(int *)p = (int)ntfsmac_mw_take_handed_over();
	return NULL;
}

/*
 * U-DMN-CLM-18 (T-M7-149): when a device whose check gave no answer (E_TIMEOUT), or could not inspect a process
 * (E_IO, T-M7-153), is checked again. Not while the
 * child of that look is still held in the kernel, then once, and at most NTFSMAC_RELOOKS_MAX times in a row; any
 * other answer, and the first check of a new clean-up, start the count anew. Until an OK the device stays busy.
 * A child that never ends: the same end after the same time, and not a silent wait.
 */
static void test_relook(void)
{
	static const ntfsmac_dmn_status answers[] = { NTFSMAC_DMN_OK, NTFSMAC_DMN_E_BUSY, NTFSMAC_DMN_E_STATE };
	ntfsmac_relook r;
	uint64_t now = 5000, gap = 0, all;
	bool busy = false;
	unsigned i, made = 0;

	memset(&r, 0, sizeof r);
	CHECK(!ntfsmac_relook_due(&r, false, now));
	for (i = 0; i < sizeof answers / sizeof answers[0]; i++) {
		ntfsmac_relook_note(&r, answers[i], 0, false, now);
		CHECK(!ntfsmac_relook_due(&r, false, now));
	}

	/* a process that cannot be inspected: the same number of tries, and busy until an OK (T-M7-153) */
	ntfsmac_relook_note(&r, NTFSMAC_DMN_E_IO, 0, false, now);
	ntfsmac_devbusy_note(&busy, NTFSMAC_DMN_E_IO, false);
	CHECK(ntfsmac_relook_due(&r, false, now));
	for (i = 0; r.wanted && i < 100; i++) {
		CHECK(busy);
		ntfsmac_relook_note(&r, NTFSMAC_DMN_E_IO, 0, true, now);
		ntfsmac_devbusy_note(&busy, NTFSMAC_DMN_E_IO, false);
	}
	CHECK_EQ_INT(i, NTFSMAC_RELOOKS_MAX);
	CHECK(busy && !ntfsmac_relook_due(&r, false, UINT64_MAX));
	/* it can be inspected now, and nobody holds the device: free, and no more tries */
	ntfsmac_relook_note(&r, NTFSMAC_DMN_E_IO, 0, false, now);
	ntfsmac_relook_note(&r, NTFSMAC_DMN_OK, 0, true, now);
	ntfsmac_devbusy_note(&busy, NTFSMAC_DMN_OK, false);
	CHECK(!busy && !ntfsmac_relook_due(&r, false, UINT64_MAX));

	/* the child of an earlier look is reaped, and the next check cannot even begin a look: no "stuck" child */
	ntfsmac_relook_note(&r, NTFSMAC_DMN_E_TIMEOUT, 4242, false, now);
	ntfsmac_relook_note(&r, NTFSMAC_DMN_E_IO, 4242, true, now);
	CHECK(r.wanted && r.pid == 0);

	/* no answer; the child is held, then reaped */
	ntfsmac_relook_note(&r, NTFSMAC_DMN_E_TIMEOUT, 4242, false, now);
	ntfsmac_devbusy_note(&busy, NTFSMAC_DMN_E_TIMEOUT, false);
	CHECK(busy);
	CHECK(!ntfsmac_relook_due(&r, true, now));
	CHECK(ntfsmac_relook_due(&r, false, now));
	/* the child was reaped at once: another child in the list says nothing about it */
	ntfsmac_relook_note(&r, NTFSMAC_DMN_E_TIMEOUT, 0, false, now);
	CHECK(ntfsmac_relook_due(&r, true, now));

	/* never an answer: a limited number of times, each after a longer pause, for longer than macOS was seen busy */
	while (r.wanted && made < 100) {
		uint64_t t = now;

		while (!ntfsmac_relook_due(&r, false, now) && now - t < 600000)
			now += 1000;
		if (made > 1)
			CHECK(now - t == 2 * gap);
		gap = now - t;
		made++;
		ntfsmac_relook_note(&r, NTFSMAC_DMN_E_TIMEOUT, 0, true, now);
	}
	CHECK_EQ_INT(made, NTFSMAC_RELOOKS_MAX);
	all = now - 5000;
	CHECK(all >= 60000 && all < 180000);
	CHECK(!ntfsmac_relook_due(&r, false, UINT64_MAX));
	CHECK(busy);

	/* the child of the look is never reaped: one more check, which makes no look (device_free()), is the last */
	ntfsmac_relook_note(&r, NTFSMAC_DMN_E_TIMEOUT, 4242, false, now);
	CHECK(!ntfsmac_relook_due(&r, true, now + all - 1000));
	CHECK(ntfsmac_relook_due(&r, true, now + all));
	ntfsmac_relook_note(&r, NTFSMAC_DMN_E_TIMEOUT, 4242, true, now + all);
	CHECK(!r.wanted);
	CHECK(!ntfsmac_relook_due(&r, true, UINT64_MAX));
	/* but when it was reaped meanwhile, and the look of that check hangs as well, the tries go on */
	ntfsmac_relook_note(&r, NTFSMAC_DMN_E_TIMEOUT, 4242, false, now);
	ntfsmac_relook_note(&r, NTFSMAC_DMN_E_TIMEOUT, 4243, true, now + all);
	CHECK(r.wanted);
	CHECK(ntfsmac_relook_due(&r, false, now + all + 4000));
	/* a new clean-up, or a repair request, begins again */
	ntfsmac_relook_note(&r, NTFSMAC_DMN_E_TIMEOUT, 0, false, now);
	CHECK(ntfsmac_relook_due(&r, false, now));
	/* the answer of the re-check decides, also when it is "held" */
	ntfsmac_relook_note(&r, NTFSMAC_DMN_E_BUSY, 0, true, now);
	CHECK(!ntfsmac_relook_due(&r, false, now));
	ntfsmac_devbusy_note(&busy, NTFSMAC_DMN_E_BUSY, false);
	CHECK(busy);
}

/*
 * U-DMN-CLM-11 (T-M7-33): the re-check of the busy state after a worker that was not reaped in
 * time has been reaped from the list of unreaped children. The rule ntfsmac_devbusy_recheck_due()
 * on its own and with the real list (a child that exits at once, handed over, then reaped); then
 * the steps of main.c with the fake Disk Arbitration layer: the failed start whose worker was held
 * keeps the claim and remembers that Apple's mount was removed; the re-check, with a device check
 * of OK and no mount, clears the busy state and releases the dissent, asking the system to mount the
 * disk again (review M1); a re-check that still finds a holder, or the volume's mount, keeps it. A
 * full list refuses a pid (review L3). The caller of a bounded run learns which child it left (T-M7-147).
 */
static void test_devbusy_recheck(void)
{
	fake_da f;
	ntfsmac_claim_ops ops;
	ntfsmac_claim_keep keep;
	bool busy = false, took = false;
	pthread_t other;
	pid_t pid;
	int i, seen = 99;

	CHECK(!ntfsmac_devbusy_recheck_due(-1, false));
	CHECK(!ntfsmac_devbusy_recheck_due(0, false));
	CHECK(!ntfsmac_devbusy_recheck_due(1, false));
	CHECK(!ntfsmac_devbusy_recheck_due(4242, true));
	CHECK(ntfsmac_devbusy_recheck_due(4242, false));

	/* with the list itself: pending until reaped, then due */
	pid = fork();
	if (pid == 0)
		_exit(0);
	CHECK(pid > 1);
	if (pid > 1) {
		ntfsmac_mw_track_unreaped(pid);
		CHECK(ntfsmac_mw_pending_has(pid));
		CHECK(!ntfsmac_devbusy_recheck_due(pid, ntfsmac_mw_pending_has(pid)));
		for (i = 0; i < 500 && ntfsmac_mw_pending_has(pid); i++) {
			(void)ntfsmac_mw_reap_pending();
			usleep(10000);
		}
		CHECK(!ntfsmac_mw_pending_has(pid));
		CHECK(ntfsmac_devbusy_recheck_due(pid, ntfsmac_mw_pending_has(pid)));
		CHECK(waitpid(pid, NULL, WNOHANG) == -1); /* reaped by the list, not left a zombie */
	}

	/*
	 * A full list (64 children stuck at once) refuses the next pid and says so (review L3): the
	 * daemon then keeps no pid for a re-check. Pid 1 is never our child, so the reap drops them all.
	 * T-M7-147: a caller of a bounded run learns which child its own thread left there: that of its last
	 * run, once, and also that the full list did not take one.
	 */
	(void)ntfsmac_mw_reap_pending();
	(void)ntfsmac_mw_take_handed_over();
	CHECK_EQ_INT(ntfsmac_mw_take_handed_over(), 0);
	for (i = 0; i < 64; i++)
		CHECK(ntfsmac_mw_track_unreaped(1));
	CHECK_EQ_INT(pthread_create(&other, NULL, other_thread, &seen), 0);
	CHECK_EQ_INT(pthread_join(other, NULL), 0);
	CHECK_EQ_INT(seen, 0); /* another thread handed over nothing */
	CHECK_EQ_INT(ntfsmac_mw_take_handed_over(), 1);
	CHECK_EQ_INT(ntfsmac_mw_take_handed_over(), 0);
	CHECK(!ntfsmac_mw_track_unreaped(1));
	CHECK_EQ_INT(ntfsmac_mw_take_handed_over(), -1);
	CHECK_EQ_INT(ntfsmac_mw_reap_pending(), 0);
	CHECK(ntfsmac_mw_track_unreaped(1));
	CHECK_EQ_INT(ntfsmac_mw_reap_pending(), 0);

	/*
	 * A failed start after Apple's mount was removed (took): the worker was held (device check
	 * BUSY), so the claim stays, and the record keeps "removed" with it (attach_finish(); the record's
	 * we_unmounted of that attach is cleared there).
	 */
	fake_init(&f, &ops, true, false);
	memset(&keep, 0, sizeof keep);
	CHECK_EQ_INT(ntfsmac_claim_take(&ops, BSD, true, "ntfs", &took), NTFSMAC_CLAIM_FREE);
	CHECK(took);
	ntfsmac_devbusy_note(&busy, NTFSMAC_DMN_E_BUSY, false);
	CHECK(!attach_end(&ops, NTFSMAC_VOL_FAILED, took, ntfsmac_claim_device_free(busy, false, false), &keep, false));
	CHECK(keep.busy && keep.we_unmounted);
	CHECK(ntfsmac_da_table_contains(&f.dissent, BSD));
	CHECK_EQ_INT(f.mounts, 0);
	/* the worker is reaped, but the re-check still finds a holder: kept, nothing released */
	ntfsmac_devbusy_note(&busy, NTFSMAC_DMN_E_BUSY, false);
	CHECK(busy);
	/* no holder, but the volume's mount is still there: kept */
	ntfsmac_devbusy_note(&busy, NTFSMAC_DMN_OK, true);
	CHECK(busy);
	CHECK(ntfsmac_da_table_contains(&f.dissent, BSD));
	CHECK_EQ_INT(f.mounts, 0);
	CHECK(keep.busy);
	/*
	 * no holder, no mount: free; the re-check releases the kept claim (devbusy_recheck_run: this
	 * call has no removed mount of its own) and the system is asked to mount the disk again once
	 */
	ntfsmac_devbusy_note(&busy, NTFSMAC_DMN_OK, false);
	CHECK(!busy);
	CHECK(ntfsmac_claim_end(&ops, BSD, NTFSMAC_VOL_FAILED, false, ntfsmac_claim_device_free(busy, false, true),
				&keep));
	CHECK(!ntfsmac_da_table_contains(&f.dissent, BSD));
	CHECK_EQ_INT(f.mounts, 1);
	CHECK(!keep.busy && !keep.we_unmounted);
	/* an end in our own state keeps the dissent but nothing for a re-check */
	fake_init(&f, &ops, false, false);
	keep.busy = true;
	keep.we_unmounted = true;
	CHECK(!attach_end(&ops, NTFSMAC_VOL_MOUNTED, false, false, &keep, false));
	CHECK(!keep.busy && !keep.we_unmounted);
	/* a volmark that may hold the device (T-M7-30) still keeps it after a re-check of OK */
	fake_init(&f, &ops, false, true);
	memset(&keep, 0, sizeof keep);
	ntfsmac_devbusy_note(&busy, NTFSMAC_DMN_OK, false);
	CHECK(!attach_end(&ops, NTFSMAC_VOL_FAILED, false, ntfsmac_claim_device_free(busy, true, true), &keep, false));
	CHECK(keep.busy);
	CHECK(ntfsmac_da_table_contains(&f.dissent, BSD));
	CHECK_EQ_INT(f.mounts, 0);
}

/* U-DMN-CLM-02: a mounted exFAT or FAT disk at daemon start is not unmounted, and is released. */
static void test_other_fs_at_start(void)
{
	static const char *const kinds[] = { "exfat", "msdos" };
	size_t i;

	for (i = 0; i < 2; i++) {
		fake_da f;
		ntfsmac_claim_ops ops;
		bool took = true;

		fake_init(&f, &ops, true, false);
		CHECK_EQ_INT(ntfsmac_claim_take(&ops, BSD, true, kinds[i], &took), NTFSMAC_CLAIM_NOT_NTFS);
		CHECK(!took);
		CHECK_EQ_INT(f.unmounts, 0);
		CHECK(f.mounted);
		/* attach_run: PROBE_FAILED, reason NOT_NTFS -> Failed */
		CHECK(ntfsmac_claim_finish(&ops, BSD, NTFSMAC_VOL_FAILED, took, true));
		CHECK(!ntfsmac_da_table_contains(&f.dissent, BSD));
		CHECK_EQ_INT(f.mounts, 0); /* nothing was taken, nothing to give back */
		CHECK(f.mounted);
	}
	/* a hot-plugged exFAT disk (the dissent refused its mount): not probed, mounted by the system */
	{
		fake_da f;
		ntfsmac_claim_ops ops;
		bool took = true;

		fake_init(&f, &ops, false, true);
		CHECK_EQ_INT(ntfsmac_claim_take(&ops, BSD, false, "exfat", &took), NTFSMAC_CLAIM_NOT_NTFS);
		CHECK(ntfsmac_claim_finish(&ops, BSD, NTFSMAC_VOL_FAILED, took, true));
		CHECK_EQ_INT(f.unmounts, 0);
		CHECK_EQ_INT(f.mounts, 1);
		CHECK(!ntfsmac_da_table_contains(&f.dissent, BSD));
	}
}

/* U-DMN-CLM-03: Apple's read-only NTFS mount is still taken over; the dissent stays. */
static void test_apple_ntfs_taken_over(void)
{
	static const char *const kinds[] = { "ntfs", "" }; /* "": kind unknown, as before */
	size_t i;

	for (i = 0; i < 2; i++) {
		fake_da f;
		ntfsmac_claim_ops ops;
		bool took = false;

		fake_init(&f, &ops, true, false);
		CHECK_EQ_INT(ntfsmac_claim_take(&ops, BSD, true, kinds[i], &took), NTFSMAC_CLAIM_FREE);
		CHECK(took);
		CHECK_EQ_INT(f.unmounts, 1);
		CHECK(!f.mounted);
		/* the volume is mounted by our worker */
		CHECK(!ntfsmac_claim_finish(&ops, BSD, NTFSMAC_VOL_MOUNTED, took, true));
		CHECK(ntfsmac_da_table_contains(&f.dissent, BSD));
		CHECK_EQ_INT(f.mounts, 0);
		CHECK(!ntfsmac_claim_finish(&ops, BSD, NTFSMAC_VOL_MOUNTING, took, true));
		CHECK(!ntfsmac_claim_finish(&ops, BSD, NTFSMAC_VOL_UNMOUNTING, took, true));
		CHECK(ntfsmac_da_table_contains(&f.dissent, BSD));
	}
	/* not mounted: no unmount at all */
	{
		fake_da f;
		ntfsmac_claim_ops ops;
		bool took = true;

		fake_init(&f, &ops, false, true);
		CHECK_EQ_INT(ntfsmac_claim_take(&ops, BSD, false, "ntfs", &took), NTFSMAC_CLAIM_FREE);
		CHECK(!took);
		CHECK_EQ_INT(f.unmounts, 0);
	}
	/* the mount was gone already (E_STATE): free, but nothing of ours to give back */
	{
		fake_da f;
		ntfsmac_claim_ops ops;
		bool took = true;

		fake_init(&f, &ops, false, false);
		CHECK_EQ_INT(ntfsmac_claim_take(&ops, BSD, true, "ntfs", &took), NTFSMAC_CLAIM_FREE);
		CHECK(!took);
		CHECK_EQ_INT(f.unmounts, 1);
	}
}

/* U-DMN-CLM-04: a failed unmount ends the attach with no dissent left behind. */
static void test_unmount_fails(void)
{
	fake_da f;
	ntfsmac_claim_ops ops;
	bool took = true;

	fake_init(&f, &ops, true, false);
	f.unmount_busy = true;
	CHECK_EQ_INT(ntfsmac_claim_take(&ops, BSD, true, "ntfs", &took), NTFSMAC_CLAIM_UNMOUNT_FAILED);
	CHECK(!took);
	CHECK(f.mounted);
	CHECK(ntfsmac_claim_finish(&ops, BSD, NTFSMAC_VOL_FAILED, took, true));
	CHECK(!ntfsmac_da_table_contains(&f.dissent, BSD));
	CHECK_EQ_INT(f.mounts, 0);
	/* the next system mount of the disk is no longer refused */
	CHECK(!ntfsmac_da_table_contains(&f.dissent, BSD));

	/* another NTFS driver's mount: left alone, released */
	fake_init(&f, &ops, true, false);
	CHECK_EQ_INT(ntfsmac_claim_take(&ops, BSD, true, "ntfs3g", &took), NTFSMAC_CLAIM_OTHER_DRIVER);
	CHECK_EQ_INT(f.unmounts, 0);
	CHECK(ntfsmac_claim_finish(&ops, BSD, NTFSMAC_VOL_FAILED, took, true));
	CHECK(!ntfsmac_da_table_contains(&f.dissent, BSD));
}

/* U-DMN-CLM-05: the daemon removed Apple's mount and then does not mount: the mount is asked for. */
static void test_give_back(void)
{
	static const ntfsmac_vol_state ends[] = { NTFSMAC_VOL_FAILED, NTFSMAC_VOL_APPEARED,
						  NTFSMAC_VOL_PROBING, NTFSMAC_VOL_DECIDING };
	size_t i;

	for (i = 0; i < sizeof ends / sizeof ends[0]; i++) {
		fake_da f;
		ntfsmac_claim_ops ops;
		bool took = false;

		fake_init(&f, &ops, true, false);
		CHECK_EQ_INT(ntfsmac_claim_take(&ops, BSD, true, "ntfs", &took), NTFSMAC_CLAIM_FREE);
		CHECK(took);
		/* the probe says corrupt or not NTFS, the policy refuses, a spawn fails, ... */
		CHECK(ntfsmac_claim_finish(&ops, BSD, ends[i], took, true));
		CHECK_EQ_INT(f.mounts, 1);
		CHECK(f.mounted);
		CHECK(!ntfsmac_da_table_contains(&f.dissent, BSD));
	}
}

/* U-DMN-CLM-06: the verdict "not NTFS", and bad arguments. */
static void test_verdict_and_args(void)
{
	static ntfsmac_probe_verdict pv;
	bool took = true;

	ntfsmac_probe_verdict_unknown(&pv); /* a probe that failed: unknown, not "not NTFS" */
	CHECK(!ntfsmac_verdict_not_ntfs(&pv));
	pv.reason_codes = NTFSMAC_PROBE_REASON_BIT(NTFSMAC_PROBE_REASON_NOT_NTFS);
	pv.state = NTFSMAC_PROBE_STATE_UNSUPPORTED;
	CHECK(ntfsmac_verdict_not_ntfs(&pv));
	pv.bitlocker = true; /* BitLocker is NTFS inside: stays visible, may be retried */
	CHECK(!ntfsmac_verdict_not_ntfs(&pv));
	pv.bitlocker = false;
	pv.is_ntfs = true;
	CHECK(!ntfsmac_verdict_not_ntfs(&pv));
	CHECK(!ntfsmac_verdict_not_ntfs(NULL));

	CHECK_EQ_INT(ntfsmac_claim_take(NULL, BSD, true, "ntfs", &took), NTFSMAC_CLAIM_UNMOUNT_FAILED);
	CHECK(!took);
	CHECK_EQ_INT(ntfsmac_claim_take(NULL, BSD, true, "exfat", NULL), NTFSMAC_CLAIM_NOT_NTFS);
	CHECK(!ntfsmac_claim_finish(NULL, BSD, NTFSMAC_VOL_FAILED, false, true));
}

/*
 * U-DMN-CLM-12 (M7-F05 review): a worker start that was killed and not reaped is a root process
 * that holds the device and that the device check cannot see: the clean-up counts the check as
 * E_BUSY, so the device stays busy and the claim is kept, whatever the check found.
 */
static void test_start_unreaped(void)
{
	bool busy = false;

	CHECK_EQ_INT(ntfsmac_devbusy_after_start(true, NTFSMAC_DMN_OK), NTFSMAC_DMN_E_BUSY);
	CHECK_EQ_INT(ntfsmac_devbusy_after_start(true, NTFSMAC_DMN_E_STATE), NTFSMAC_DMN_E_BUSY);
	CHECK_EQ_INT(ntfsmac_devbusy_after_start(false, NTFSMAC_DMN_OK), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(ntfsmac_devbusy_after_start(false, NTFSMAC_DMN_E_STATE), NTFSMAC_DMN_E_STATE);
	CHECK_EQ_INT(ntfsmac_devbusy_after_start(false, NTFSMAC_DMN_E_IO), NTFSMAC_DMN_E_IO);
	ntfsmac_devbusy_note(&busy, ntfsmac_devbusy_after_start(true, NTFSMAC_DMN_OK), false);
	CHECK(busy);
	CHECK(!ntfsmac_devbusy_free(busy, true));
}

/*
 * U-DMN-CLM-13 (M7-D01, T-M7-72): the gate right before a session begins. The flag that a repair
 * sets after the attach's first check (its volmark was killed and not reaped) refuses the session
 * with `spawn`, a stop with `stopping` (also when both hold), and the refused attach keeps the
 * claim: the device is not free.
 */
static void test_begin_gate(void)
{
	fake_da f;
	ntfsmac_claim_ops ops;
	bool held = false, took = false;

	CHECK_EQ_INT(ntfsmac_begin_gate(false, held), NTFSMAC_VREASON_NONE); /* as at the first check */
	held = true; /* the repair, on the journal queue, while the attach waits for that queue */
	CHECK_EQ_INT(ntfsmac_begin_gate(false, held), NTFSMAC_VREASON_SPAWN);
	CHECK_EQ_INT(ntfsmac_begin_gate(true, false), NTFSMAC_VREASON_STOPPING);
	CHECK_EQ_INT(ntfsmac_begin_gate(true, true), NTFSMAC_VREASON_STOPPING);

	fake_init(&f, &ops, true, false);
	CHECK_EQ_INT(ntfsmac_claim_take(&ops, BSD, true, "ntfs", &took), NTFSMAC_CLAIM_FREE);
	CHECK(!ntfsmac_claim_finish(&ops, BSD, NTFSMAC_VOL_FAILED, took, ntfsmac_claim_device_free(false, held, true)));
	CHECK(ntfsmac_da_table_contains(&f.dissent, BSD));
	CHECK_EQ_INT(f.mounts, 0);
}

/*
 * U-DMN-CLM-14 (M7-D02, T-M7-73): the busy state ends when its cause does, and not before. The steps
 * are those of devbusy_revise() in main.c: the unreaped child (ntfsmac_unreaped_may_hold), the device
 * check, the look at the mount.
 */
static void test_busy_cause_ends(void)
{
	ntfsmac_unreaped_rec u = { 0 };
	bool busy = false;

	/* when a repair asks for a check: a busy device only, never one that a volmark may hold */
	CHECK(ntfsmac_repair_recheck_wanted(true, false));
	CHECK(!ntfsmac_repair_recheck_wanted(true, true));
	CHECK(!ntfsmac_repair_recheck_wanted(false, false));
	CHECK(!ntfsmac_repair_recheck_wanted(false, true));

	/* (a) a left mount, no holder; the retry removed it: free */
	ntfsmac_devbusy_note(&busy, NTFSMAC_DMN_OK, true);
	CHECK(busy);
	ntfsmac_devbusy_note(&busy, ntfsmac_devbusy_after_start(ntfsmac_unreaped_may_hold(&u, false), NTFSMAC_DMN_OK),
			     false);
	CHECK(!busy);

	/* (b) a worker start killed and not reaped: the record follows its pid */
	ntfsmac_unreaped_hand_over(&u, 4242, false);
	CHECK_EQ_INT(u.pid, 4242);
	CHECK_EQ_INT((int)u.gen, 1);
	CHECK(!u.lost);
	CHECK(!ntfsmac_devbusy_recheck_due(u.pid, true));
	CHECK(ntfsmac_unreaped_may_hold(&u, true));
	ntfsmac_devbusy_note(&busy, ntfsmac_devbusy_after_start(ntfsmac_unreaped_may_hold(&u, true), NTFSMAC_DMN_OK),
			     false);
	CHECK(busy); /* also at a later teardown whose own device check says OK */
	/* reaped: a re-check is due, and it finds the device free */
	CHECK(ntfsmac_devbusy_recheck_due(u.pid, false));
	CHECK(!ntfsmac_unreaped_may_hold(&u, false));
	ntfsmac_devbusy_note(&busy, ntfsmac_devbusy_after_start(ntfsmac_unreaped_may_hold(&u, false), NTFSMAC_DMN_OK),
			     false);
	CHECK(!busy);

	/* a second child after the first was reaped: followed as the first */
	ntfsmac_unreaped_hand_over(&u, 4243, false);
	CHECK(u.pid == 4243 && u.gen == 2 && !u.lost);
	/* a third while the second is still there: the second is lost, never free until the disk goes */
	ntfsmac_unreaped_hand_over(&u, 4244, true);
	CHECK(u.pid == 4244 && u.lost);
	CHECK(ntfsmac_unreaped_may_hold(&u, false));
	ntfsmac_unreaped_reset(&u);
	CHECK(u.pid == 0 && !u.lost && u.gen == 3);
	CHECK(!ntfsmac_unreaped_may_hold(&u, false));
	/* the full list did not take it: nothing can tell when it ends */
	ntfsmac_unreaped_hand_over(&u, -1, false);
	CHECK(u.pid == 0 && u.lost);
	CHECK(ntfsmac_unreaped_may_hold(&u, false));
	CHECK(ntfsmac_unreaped_may_hold(NULL, false)); /* fail closed */
	ntfsmac_unreaped_hand_over(NULL, 2, false);
	ntfsmac_unreaped_reset(NULL);
}

/*
 * U-DMN-CLM-15 (M7-D02, M7-D03 review): the last look before a kept claim is released, and what a
 * begin leaves on the record for the next job of the journal queue.
 */
static void test_last_look_and_publish(void)
{
	ntfsmac_session_start res;
	bool held = true;

	CHECK_EQ_INT(ntfsmac_claim_last_look(false, 0), NTFSMAC_CLAIM_LOOK_RELEASE);
	/* a repair started since the first read: not released under it, its end does it */
	CHECK_EQ_INT(ntfsmac_claim_last_look(false, 1), NTFSMAC_CLAIM_LOOK_LATER);
	/* a mount request cleared `keep.busy` for its attach: never put back */
	CHECK_EQ_INT(ntfsmac_claim_last_look(true, 0), NTFSMAC_CLAIM_LOOK_DROP);
	CHECK_EQ_INT(ntfsmac_claim_last_look(true, 1), NTFSMAC_CLAIM_LOOK_DROP);

	memset(&res, 0, sizeof res);
	res.mode = NTFSMAC_VMODE_RW;
	CHECK_EQ_INT(ntfsmac_begin_publish(NTFSMAC_DMN_OK, &res, &held), NTFSMAC_VMODE_RW);
	CHECK(!held);
	res.mode = NTFSMAC_VMODE_RO;
	CHECK_EQ_INT(ntfsmac_begin_publish(NTFSMAC_DMN_OK, &res, &held), NTFSMAC_VMODE_RO);
	CHECK(!held);
	/* refused: no session; held only when volmark set was killed and not reaped (-4) */
	res.mode = NTFSMAC_VMODE_NONE;
	CHECK_EQ_INT(ntfsmac_begin_publish(NTFSMAC_DMN_E_DENIED, &res, &held), NTFSMAC_VMODE_NONE);
	CHECK(!held);
	res.device_held = true;
	CHECK_EQ_INT(ntfsmac_begin_publish(NTFSMAC_DMN_E_DENIED, &res, &held), NTFSMAC_VMODE_NONE);
	CHECK(held);
}

/*
 * U-DMN-CLM-16 (T-M7-88): a `mount` request that comes while an attach end releases the claim. The table:
 * what the record has, what the end found, a request before the read (it is in the copy: the same request) or
 * after it, a released and a kept claim. Then the steps with the fake Disk Arbitration layer.
 */
static void test_keep_merge(void)
{
	static const struct {
		ntfsmac_claim_keep now, result;
		bool same_request, released;
		ntfsmac_claim_keep want;
	} rows[] = {
		/* no request since the read: the result of the end, whatever the record had */
		{{false, false}, {true, true}, true, false, {true, true}},
		{{false, false}, {true, false}, true, false, {true, false}},
		{{true, true}, {false, false}, true, true, {false, false}},
		{{true, true}, {false, false}, true, false, {false, false}}, /* an end in our own state */
		/* a request since the read, and the end kept the claim: not busy again; "removed" is handed on */
		{{false, false}, {true, true}, false, false, {false, true}},
		{{false, false}, {true, false}, false, false, {false, false}},
		{{false, true}, {true, false}, false, false, {false, true}},
		/* a request since the read, and the end released the claim: the record stays as the request left it */
		{{false, false}, {false, false}, false, true, {false, false}},
		{{false, true}, {false, false}, false, true, {false, true}},
		{{false, false}, {true, true}, false, true, {false, false}},
	};
	fake_da f;
	ntfsmac_claim_ops ops;
	ntfsmac_claim_keep keep;
	bool took = false;
	size_t i;

	for (i = 0; i < sizeof rows / sizeof rows[0]; i++) {
		ntfsmac_claim_keep k = ntfsmac_claim_keep_merge(rows[i].now, rows[i].result, rows[i].same_request,
								rows[i].released);

		if (k.busy != rows[i].want.busy || k.we_unmounted != rows[i].want.we_unmounted) {
			fprintf(stderr, "FAIL merge row %zu: busy %d, removed %d\n", i, k.busy, k.we_unmounted);
			g_failures++;
		}
	}

	/* Apple's mount was removed, the start failed, the device is not free; a request comes in between */
	fake_init(&f, &ops, true, false);
	memset(&keep, 0, sizeof keep);
	CHECK_EQ_INT(ntfsmac_claim_take(&ops, BSD, true, "ntfs", &took), NTFSMAC_CLAIM_FREE);
	CHECK(took);
	CHECK(!attach_end(&ops, NTFSMAC_VOL_FAILED, took, false, &keep, true));
	/* the re-check of the device has nothing to release: the dissent is the request's now */
	CHECK(!keep.busy);
	CHECK(ntfsmac_da_table_contains(&f.dissent, BSD));
	CHECK_EQ_INT(f.mounts, 0);
	/* the request's attach ends with the device free: released, and Apple's mount is asked for once */
	CHECK(attach_end(&ops, NTFSMAC_VOL_FAILED, false, true, &keep, false));
	CHECK(!ntfsmac_da_table_contains(&f.dissent, BSD));
	CHECK_EQ_INT(f.mounts, 1);
	CHECK(!keep.busy && !keep.we_unmounted);
}

/* U-DMN-CLM-17 (T-M7-88): "the device is proven free" after a worker; each fact alone says no. */
static void test_settle_device_free(void)
{
	int st;

	for (st = NTFSMAC_DMN_OK; st <= NTFSMAC_DMN_E_RANGE; st++) {
		bool none = st == NTFSMAC_DMN_OK || st == NTFSMAC_DMN_E_STATE; /* no holder; no device known */

		CHECK_EQ_INT(ntfsmac_settle_device_free((ntfsmac_dmn_status)st, false, true), none);
		CHECK(!ntfsmac_settle_device_free((ntfsmac_dmn_status)st, true, true));
		CHECK(!ntfsmac_settle_device_free((ntfsmac_dmn_status)st, false, false));
		CHECK(!ntfsmac_settle_device_free((ntfsmac_dmn_status)st, true, false));
	}
}

int main(void)
{
	test_keep_merge();
	test_settle_device_free();
	test_classify();
	test_kind_from_da();
	test_device_not_free();
	test_device_busy_sticky();
	test_start_unreaped();
	test_begin_gate();
	test_busy_cause_ends();
	test_last_look_and_publish();
	test_volmark_held();
	test_relook();
	test_devbusy_recheck();
	test_other_fs_at_start();
	test_apple_ntfs_taken_over();
	test_unmount_fails();
	test_give_back();
	test_verdict_and_args();
	if (g_failures != 0) {
		fprintf(stderr, "claim_test: %d failure(s)\n", g_failures);
		return 1;
	}
	printf("claim_test: OK\n");
	return 0;
}

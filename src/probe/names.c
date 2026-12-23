/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Directory walk for check 5 (hiberfil.sys) and check 5a (names that are not
 * NFC). See names.h.
 *
 * The walk is breadth first over a table of directories, not recursive: a
 * directory found during a listing is appended to the table and listed later,
 * so the depth of the tree costs no stack and a loop in the index structure
 * (a directory reachable twice) is cut by a set of record numbers. Every limit
 * that stops the walk (directory count, name memory, time) makes it
 * incomplete, which the caller reports as `unknown`, never as `clean`.
 *
 * The caller reports a walk that only the time budget ended with a code of its own,
 * NAMES_TIMED_OUT, and both repairs accept that one (T-M7-81). THE RULE for it: no check that
 * was made failed. Directories that were not listed yet were checked in their record only.
 * Damage in the rest cannot be ruled out (ADR-023 lists what is not checked). A check that
 * failed is CHECK_FAILED, whether the time ran out or not. Four things keep the rule:
 *   - every step says how it ended (`step`), and STEP_LATE is given only at the place that
 *     read the clock; whatever is not known to be the time is STEP_FAILED;
 *   - the clock is looked at between index blocks only: an index root or a block that was read
 *     is judged to its end (fill()), and check 5 judges what ntfs_readdir() could not open
 *     (the root is read long before it is walked);
 *   - the $MFT pass makes the walk's own checks on every directory record that it has in memory
 *     (dir_damaged()), because the walk may never come to that directory;
 *   - what no step could judge yet is judged when the time has run out (only_the_time()).
 *
 * The root is listed before the walk, for check 5: that needs no other directory and
 * not the $MFT pass below. When check 5 or a check before it has set a code that both
 * repair gates refuse, the volume stays read-only or refused whatever its names are,
 * and the scan ends there (T-M7-81). Otherwise the walk starts with the entries of
 * that listing, kept in memory: reading a large root twice can take seconds on a
 * spinning disk, which the walk of a clean volume may need.
 *
 * Entries come from ntfs_readdir() with the volume as ntfs_device_mount() leaves
 * it: case sensitive, hidden and system names shown, so every Win32 and POSIX
 * name of the index reaches the callback. DOS (8.3) names are not compared: they
 * are ASCII, and the listing of a Mac mount skips them too. But a directory that
 * is reached only by its DOS name is still walked: a path that names it opens it
 * (T-M7-61).
 *
 * Whether an entry is a directory is decided by the child's MFT record, never by
 * the parent's index key (T-M7-61, M7-F01): before the walk, one sequential read
 * of $MFT marks every in-use record with MFT_RECORD_IS_DIRECTORY (see mft_dirs()).
 * After a complete walk, a marked directory that the walk did not reach, but that
 * the engine could open and look into, makes the walk incomplete (orphan_dirs()).
 */
#include "posix.h"
#include "names.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <ntfs-3g/dir.h>
#include <ntfs-3g/inode.h>
#include <ntfs-3g/attrib.h>
#include <ntfs-3g/layout.h>
#include <ntfs-3g/logging.h>
#include <ntfs-3g/mft.h>
#include <ntfs-3g/mst.h>
#include <ntfs-3g/unistr.h>

#include "devio.h"
#include "nfc.h"
#include "probe_core.h"
#include "state.h"
#include "text.h"

#define MAX_DIRS (1u << 22)          /* 4 Mi directories */
#define MAX_ARENA_UNITS (1u << 25)   /* 32 Mi UTF-16 units (64 MiB) of directory names */
#define MAX_HIBER_CANDIDATES 16
#define HIBER_HEADER 4096
#define MAX_MFT_RECORDS (UINT64_C(1) << 28) /* 256 Mi records: a map of 32 MiB */
#define MFT_CHUNK (1u << 20)                /* bytes of $MFT per read */
#define MFT_NOTES (MFT_CHUNK / 512)         /* the runs of $MFT in it: at most one per sector */

typedef struct dir_ent {
	uint64_t rec;      /* MFT record number */
	uint32_t parent;   /* index of the parent in the table, UINT32_MAX for the root */
	uint32_t name_off; /* into the name arena */
	uint16_t name_len;
} dir_ent;

/* A directory reached by a DOS name, queued when its parent has been listed. */
typedef struct dos_dir {
	uint64_t rec;
	uint32_t name_off; /* into dosname */
	uint16_t name_len;
} dos_dir;

/* An entry of the root as ntfs_readdir() gave it. */
typedef struct root_ent {
	MFT_REF mref;
	uint32_t name_off; /* into rootname */
	unsigned dt_type;
	uint8_t name_len, name_type;
} root_ent;

/* How a step of the scan ended. */
typedef enum step {
	STEP_DONE,
	STEP_LATE,  /* the budget ran out, and nothing else stopped the step */
	STEP_FAILED /* anything else: a read error, damage, another limit, no memory, no clock */
} step;

typedef struct scan {
	ntfs_volume *vol;
	names_result *r;
	int64_t budget_ms;
	struct timespec t0;
	step stop;       /* why fill() stopped the listing; STEP_DONE: it did not */
	ntfs_inode *dir; /* the directory that read_dir() is listing */
	bool bad_record; /* the $MFT pass read a record in use that is damaged: see mft_dirs() */

	dir_ent *dirs;
	size_t ndirs, cap_dirs;
	uint16_t *arena;
	size_t arena_len, arena_cap;
	uint64_t *seen; /* open addressing, entries are record number + 1, 0 is empty */
	size_t seen_cap, seen_count;
	size_t cur; /* the directory being listed */

	uint8_t *dirmap; /* bit k: record k is in use and has MFT_RECORD_IS_DIRECTORY */
	uint64_t dirmap_recs;
	uint64_t mft_read; /* the pass has read the records below this one */
	bool walk;       /* check 5a follows, unless check 5 finds something */
	bool check5;     /* the listing of the root for check 5: see check5_entry() */
	bool root_bad;   /* check 5: an entry of the root whose record cannot be opened */
	bool keep_root;  /* the walk takes the root from `root`; false: it reads the root again */
	bool root_lost;  /* the entries were not kept: they are not judged until they are read again */
	root_ent *root;
	size_t nroot, cap_root;
	ntfschar *rootname; /* their names, at most MAX_ARENA_UNITS */
	size_t rootname_len, rootname_cap;
	dos_dir *dos;    /* DOS-named directories of the directory being listed */
	size_t ndos, cap_dos;
	uint16_t *dosname; /* their names; counted with the arena against MAX_ARENA_UNITS */
	size_t dosname_len, dosname_cap;
	uint8_t *dosmap; /* bit k: record k is in `dos` (one note per record and listing) */

	uint64_t hib[MAX_HIBER_CANDIDATES];
	unsigned nhib;
	bool hib_overflow;
	ntfschar hibname[12];
} scan;

static const char hiberfile_name[] = "hiberfil.sys";

/* ---- time --------------------------------------------------------------- */

/* STEP_DONE: there is time left. */
static step check_time(const scan *s)
{
	struct timespec now;
	int64_t ms;

	if (s->budget_ms == 0)
		return STEP_LATE;
	if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
		return STEP_FAILED; /* no clock: stop rather than run unbounded */
	ms = (int64_t)(now.tv_sec - s->t0.tv_sec) * 1000 + (now.tv_nsec - s->t0.tv_nsec) / 1000000;
	return ms >= s->budget_ms ? STEP_LATE : STEP_DONE;
}

/* ---- set of record numbers ---------------------------------------------- */

static size_t slot(uint64_t key, size_t cap)
{
	return (size_t)((key * UINT64_C(0x9E3779B97F4A7C15)) >> 20) & (cap - 1);
}

static bool seen_grow(scan *s)
{
	size_t ncap = s->seen_cap ? s->seen_cap * 2 : 1024, i;
	uint64_t *n = calloc(ncap, sizeof(*n));

	if (!n)
		return false;
	for (i = 0; i < s->seen_cap; i++) {
		size_t j;

		if (!s->seen[i])
			continue;
		j = slot(s->seen[i], ncap);
		while (n[j])
			j = (j + 1) & (ncap - 1);
		n[j] = s->seen[i];
	}
	free(s->seen);
	s->seen = n;
	s->seen_cap = ncap;
	return true;
}

/* 1 if inserted, 0 if already there, -1 on memory failure. */
static int seen_insert(scan *s, uint64_t rec)
{
	uint64_t key = rec + 1;
	size_t j;

	if ((s->seen_count + 1) * 2 > s->seen_cap && !seen_grow(s))
		return -1;
	j = slot(key, s->seen_cap);
	while (s->seen[j]) {
		if (s->seen[j] == key)
			return 0;
		j = (j + 1) & (s->seen_cap - 1);
	}
	s->seen[j] = key;
	s->seen_count++;
	return 1;
}

static bool seen_has(const scan *s, uint64_t rec)
{
	uint64_t key = rec + 1;
	size_t j;

	if (!s->seen_cap)
		return false;
	j = slot(key, s->seen_cap);
	while (s->seen[j]) {
		if (s->seen[j] == key)
			return true;
		j = (j + 1) & (s->seen_cap - 1);
	}
	return false;
}

/* ---- directory table ----------------------------------------------------- */

static bool add_dir(scan *s, uint64_t rec, uint32_t parent, const uint16_t *name, size_t len)
{
	dir_ent *d;
	int ins = seen_insert(s, rec);

	if (ins < 0)
		return false;
	if (ins == 0)
		return true; /* listed already or queued: nothing to add */
	if (s->ndirs >= MAX_DIRS || s->arena_len + len > MAX_ARENA_UNITS)
		return false;
	if (s->ndirs == s->cap_dirs) {
		size_t ncap = s->cap_dirs ? s->cap_dirs * 2 : 256;
		dir_ent *n = realloc(s->dirs, ncap * sizeof(*n));

		if (!n)
			return false;
		s->dirs = n;
		s->cap_dirs = ncap;
	}
	if (s->arena_len + len > s->arena_cap) {
		size_t ncap = s->arena_cap ? s->arena_cap * 2 : 4096;
		uint16_t *n;

		while (ncap < s->arena_len + len)
			ncap *= 2;
		n = realloc(s->arena, ncap * sizeof(*n));
		if (!n)
			return false;
		s->arena = n;
		s->arena_cap = ncap;
	}
	d = &s->dirs[s->ndirs++];
	d->rec = rec;
	d->parent = parent;
	d->name_off = (uint32_t)s->arena_len;
	d->name_len = (uint16_t)len;
	if (len)
		memcpy(s->arena + s->arena_len, name, len * sizeof(*name));
	s->arena_len += len;
	return true;
}

#define PATH_CAP (NTFSMAC_PROBE_NONNFC_PATH_MAX_BYTES + 1)

/*
 * Append "/" and one component of k bytes. Returns false if anything was cut: then nothing
 * may follow, so that the entry stays a prefix of the real path (T-M7-41). A "/" whose
 * component contributed no byte is taken back: the entry never ends in a separator that
 * the real path does not end in.
 */
static bool append_component(char *out, size_t *outlen, const char *comp, size_t k)
{
	size_t before = *outlen, after;
	bool cut;

	after = probe_utf8_append_cut(out, before, PATH_CAP, "/", 1, &cut);
	if (cut)
		return false; /* not even the separator fits */
	*outlen = probe_utf8_append_cut(out, after, PATH_CAP, comp, k, &cut);
	if (cut && *outlen == after) {
		*outlen = before;
		out[before] = '\0';
	}
	return !cut;
}

/*
 * "/a/b/name" of an entry in directory `dir`, as UTF-8 cut at 512 bytes on a
 * code point boundary. The chain of parents is a tree built by the walk, so
 * it ends at the root. After the first cut nothing more is appended, so the
 * result is always a prefix of the real path.
 */
static void build_path(const scan *s, size_t dir, const uint16_t *name, size_t len, char *out)
{
	size_t depth = 0, i, n = 0, outlen = 0;
	uint32_t *chain;
	char tmp[NTFSMAC_NFC_MAX_UNITS * 4 + 1];
	bool more = true;

	for (i = dir; s->dirs[i].parent != UINT32_MAX; i = s->dirs[i].parent)
		depth++;
	chain = depth ? malloc(depth * sizeof(*chain)) : NULL;
	out[0] = '\0';
	if (depth && !chain) { /* out of memory: say what we know */
		probe_utf8_append(out, 0, PATH_CAP, "/", 1);
		return;
	}
	for (i = dir; s->dirs[i].parent != UINT32_MAX; i = s->dirs[i].parent)
		chain[n++] = (uint32_t)i;
	while (n > 0 && more) {
		const dir_ent *d = &s->dirs[chain[--n]];
		size_t k = probe_utf16_to_utf8(s->arena + d->name_off, d->name_len, tmp, sizeof(tmp));

		more = append_component(out, &outlen, tmp, k);
	}
	free(chain);
	if (more) {
		size_t k = probe_utf16_to_utf8(name, len, tmp, sizeof(tmp));

		(void)append_component(out, &outlen, tmp, k);
	}
}

/* ---- directory records ---------------------------------------------------- */

/* Open directory `rec` and list it through `f`: 0 done, 1 the listing ended early, -1 it cannot be
 * opened (or closed). */
static int read_dir(scan *s, uint64_t rec, ntfs_filldir_t f)
{
	ntfs_inode *ni = ntfs_inode_open(s->vol, MK_MREF(rec, 0));
	s64 pos = 0;
	int rc;

	if (!ni)
		return -1;
	s->dir = ni;
	rc = ntfs_readdir(ni, &pos, s, f) != 0;
	s->dir = NULL;
	return ntfs_inode_close(ni) != 0 ? -1 : rc;
}

/* The device layer below the volume (probe.c mounts through devio_ops). */
static devio *device_of(const scan *s)
{
	return s->vol->dev->d_private;
}

/* For dir_damaged(): ntfs_readdir() may have tried to open the record of this entry, to say what type
 * it is. That is not a check of the directory's own record, so a read refused for it is forgotten. */
static int pass_entry(void *ctx, const ntfschar *name, const int name_len, const int name_type,
		      const s64 pos, const MFT_REF mref, const unsigned dt_type)
{
	(void)name;
	(void)name_len;
	(void)name_type;
	(void)pos;
	(void)mref;
	(void)dt_type;
	device_of(ctx)->refused = false;
	return 0;
}

/*
 * Whether directory record `rec`, which the $MFT pass has just read, fails a check that the walk makes
 * on it before it lists an index block. It is not a copy of these checks: the record is opened and
 * listed by the same two calls as in the walk, with the device shut, so the library gets the part of
 * $MFT that is in memory and nothing else. It goes on until it needs a read. What fails before that is
 * wrong in what was read: the sizes and the attribute chain of the record, an attribute list in it, the
 * $I30 index root with its entries, an index bitmap in it, the run list of the index blocks (each of
 * them also when it is in an extension record in the same part of $MFT). When a read is refused, the
 * rest is not known, and that is no failure. `ext`: an extension record, which cannot be opened alone.
 */
static bool dir_damaged(scan *s, uint64_t rec, bool ext)
{
	int rc;

	devio_shut(device_of(s));
	rc = read_dir(s, rec, pass_entry);
	devio_unshut(device_of(s));
	return !device_of(s)->refused && (rc > 0 || (rc < 0 && !ext));
}

/*
 * Mark every record of $MFT that is in use and has MFT_RECORD_IS_DIRECTORY: the bit the
 * worker's getattr (src/ntfs-3g.c) uses to call a path a directory. The type ntfs_readdir()
 * gives comes from the parent's index key instead (the I30 bit, or for a key with the system
 * attribute the Interix forms FIFO, SOCK, BLK, CHR), and a key can say "file" for a record that
 * is a directory (T-M7-61, M7-F01). fill() asks this map for every entry the key does not call
 * a directory.
 *
 * Why a map read in one pass and not a record read per entry: a read of each child's record
 * costs one read that is not sequential per file, which on a large volume or a spinning disk
 * would spend the 15 s budget (N23, ARCHITECTURE.md section 9) and turn clean volumes into
 * `unknown`. This pass reads $MFT through the engine's own runlist in chunks of 1 MiB, in
 * order, about 1 KiB per file, and it decides at the time of the listing, so the walk still
 * queues the directory under its real path and check 5a reports its names, not only `unknown`.
 * The flags are in the first sector of a record, which the update sequence never changes, so
 * the map needs no fix-up; a record that is marked but cannot be opened (a torn record) is queued
 * and then fails the walk, as any directory that cannot be listed does.
 *
 * But the walk may never come to it, so the pass also notes that a record in use is damaged
 * (`bad_record`, for only_the_time()): a directory that fails a check of the walk (dir_damaged()), an
 * extension record that the library would not take (it may hold the index root of a large directory),
 * and any record without its magic or with a wrong fix-up (what its flags say is not certain). That
 * alone does not fail the walk: a complete walk says itself which directories it could not list.
 *
 * ntfs_attr_pread() gives
 * zeros for the part of $MFT beyond its initialized size, so those records are not marked; the
 * engine refuses to read them at all (ntfs_mft_records_read(): ESPIPE), so the worker cannot open
 * them either. Any read error, a $MFT of more than MAX_MFT_RECORDS records or the time budget
 * ends the walk; check 5 has its answer by then.
 */
static step mft_dirs(scan *s)
{
	ntfs_attr *na = s->vol->mft_na;
	uint32_t rs = s->vol->mft_record_size;
	uint64_t nrec, k = 0;
	size_t chunk_recs;
	devio_note *notes;
	uint8_t *buf;
	step st = STEP_DONE;

	if (!na || rs < sizeof(MFT_RECORD) || na->data_size <= 0)
		return STEP_FAILED;
	nrec = (uint64_t)na->data_size / rs;
	if (nrec > MAX_MFT_RECORDS)
		return STEP_FAILED;
	chunk_recs = rs >= MFT_CHUNK ? 1 : MFT_CHUNK / rs;
	s->dirmap = calloc((size_t)(nrec / 8 + 1), 1);
	buf = malloc(chunk_recs * rs);
	notes = malloc(MFT_NOTES * sizeof(*notes));
	if (!s->dirmap || !buf || !notes) {
		free(buf);
		free(notes);
		return STEP_FAILED;
	}
	s->dirmap_recs = nrec;
	while (k < nrec) {
		size_t n = nrec - k < chunk_recs ? (size_t)(nrec - k) : chunk_recs, j;
		s64 want = (s64)(n * rs);
		u32 levels;

		st = check_time(s);
		if (st != STEP_DONE)
			break;
		devio_note_reads(device_of(s), notes, MFT_NOTES);
		if (ntfs_attr_pread(na, (s64)(k * rs), want, buf) != want) {
			st = STEP_FAILED;
			break;
		}
		/* The directories first, while the buffer is still what the device gave. The library would
		 * log every read that is refused, which is no error here. */
		levels = ntfs_log_clear_levels(NTFS_LOG_LEVEL_ERROR | NTFS_LOG_LEVEL_PERROR);
		for (j = 0; j < n; j++) {
			const MFT_RECORD *m = (const MFT_RECORD *)(const void *)(buf + j * rs);

			if (!(m->flags & MFT_RECORD_IN_USE) || !(m->flags & MFT_RECORD_IS_DIRECTORY))
				continue;
			s->dirmap[(k + j) >> 3] |= (uint8_t)(1u << ((k + j) & 7));
			if (dir_damaged(s, k + j, m->base_mft_record != 0))
				s->bad_record = true;
		}
		(void)ntfs_log_set_levels(levels);
		for (j = 0; j < n; j++) {
			MFT_RECORD *m = (MFT_RECORD *)(void *)(buf + j * rs);

			if (!(m->flags & MFT_RECORD_IN_USE))
				continue;
			if (!ntfs_is_file_record(m->magic) ||
			    ntfs_mst_post_read_fixup_warn((NTFS_RECORD *)(void *)m, rs, FALSE) != 0 ||
			    (m->base_mft_record != 0 && ntfs_mft_record_check(s->vol, k + j, m) != 0))
				s->bad_record = true;
		}
		k += n;
		s->mft_read = k;
	}
	devio_note_reads(device_of(s), NULL, 0);
	free(notes);
	free(buf);
	return st;
}

static bool dir_record(const scan *s, uint64_t rec)
{
	return rec < s->dirmap_recs && (s->dirmap[rec >> 3] & (1u << (rec & 7))) != 0;
}

/*
 * Whether record `rec`, marked in the map but not reached by the walk, could be a directory the
 * worker reaches by a path: 1 it could, 0 it cannot, -1 read error. The record is read as the
 * engine reads it (ntfs_mft_records_read(): the fix-up applied, its result ignored, so a torn
 * record has the magic BAAD and an invalid update sequence array leaves the record as it is), and
 * only these records are left out, each of which the engine cannot use as a directory:
 *   - no FILE magic: ntfs_mft_record_check() refuses it, the record cannot be opened;
 *   - no $STANDARD_INFORMATION in the record itself: ntfs_inode_real_open() looks it up before it
 *     reads any attribute list, and fails without it. An extension record of a large directory has
 *     none ($STANDARD_INFORMATION is always in the base record), so this is the rule that keeps
 *     them out, whatever its flags say;
 *   - neither an $INDEX_ROOT (of any name) nor an $ATTRIBUTE_LIST in the record: there is no index
 *     for ntfs_readdir() or ntfs_inode_lookup_by_name() to read, so nothing below it has a path.
 * Each rule needs a record the engine cannot open or look into, so a record left out by an
 * attacker is unreachable for the worker too. A record whose attributes cannot be parsed to their
 * end is kept (fail closed).
 */
static int could_be_listed(scan *s, uint64_t rec, uint8_t *buf)
{
	uint32_t rs = s->vol->mft_record_size, off, in_use;
	const MFT_RECORD *m = (const MFT_RECORD *)(const void *)buf;
	bool si = false, index = false;

	if (ntfs_attr_pread(s->vol->mft_na, (s64)(rec * rs), (s64)rs, buf) != (s64)rs)
		return -1;
	(void)ntfs_mst_post_read_fixup_warn((NTFS_RECORD *)(void *)buf, rs, FALSE);
	if (!ntfs_is_file_record(m->magic))
		return 0;
	off = le16_to_cpu(m->attrs_offset);
	in_use = le32_to_cpu(m->bytes_in_use);
	if (in_use > rs)
		return 1;
	for (;;) {
		uint32_t type, len;

		if (off > in_use || in_use - off < 4)
			return 1;
		memcpy(&type, buf + off, 4);
		type = le32_to_cpu(type);
		if (type == 0xFFFFFFFFu)
			break;
		if (in_use - off < 8)
			return 1;
		memcpy(&len, buf + off + 4, 4);
		len = le32_to_cpu(len);
		if (len < 16 || len > in_use - off)
			return 1;
		if (type == 0x10)
			si = true;
		else if (type == 0x20 || type == 0x90)
			index = true;
		off += len;
	}
	return si && index ? 1 : 0;
}

/*
 * After a complete walk: every directory of the map must have been reached (T-M7-61, R1 of the
 * re-verification of M7-F01). ntfs_readdir() lists an index block only if its bit in the index
 * $BITMAP is set, but ntfs_inode_lookup_by_name() follows the sub-node VCNs of the B-tree and never
 * reads the bitmap, so a directory in a linked block with a clear bit is reached by its path while
 * no listing shows it; any other directory no listing reaches (an orphan on a damaged volume) is
 * treated the same. On a clean volume every in-use directory has a name in the walked tree: mkntfs
 * marks only the root (record 5, where the walk starts) and $Extend (11, listed in the root, which
 * the walk enters like any directory, with $RmMetadata, $Txf, $TxfLog and $Deleted below it) as
 * directories; the view indexes ($Secure, $ObjId, $Quota, $Reparse) carry MFT_RECORD_IS_VIEW_INDEX,
 * not MFT_RECORD_IS_DIRECTORY. Only records the engine could not use are left out
 * (could_be_listed()). The map holds only directories, so this costs one bit test per record and
 * one read per unreached directory, within the budget. False: the walk is incomplete. That is a
 * failure also when the time ran out: the budget is asked only with an unreached directory at hand
 * that nobody has looked into, so "nothing bad was found" cannot be said (T-M7-81).
 */
static bool orphan_dirs(scan *s)
{
	uint8_t *buf;
	uint64_t k;
	bool ok = true;

	buf = malloc(s->vol->mft_record_size);
	if (!buf)
		return false;
	for (k = 0; k < s->dirmap_recs && ok; k++) {
		if (!(k & 7) && !s->dirmap[k >> 3]) {
			k += 7; /* a byte of the map without a directory */
			continue;
		}
		if (!(s->dirmap[k >> 3] & (1u << (k & 7))) || seen_has(s, k))
			continue;
		if (check_time(s) != STEP_DONE || could_be_listed(s, k, buf) != 0)
			ok = false;
	}
	free(buf);
	return ok;
}

/* Whether record `rec` is a directory, from the record itself: 1 yes, 0 no, -1 it cannot be opened. */
static int opened_is_dir(const scan *s, uint64_t rec)
{
	ntfs_inode *ni = ntfs_inode_open(s->vol, MK_MREF(rec, 0));
	bool is_dir;

	if (!ni)
		return -1;
	is_dir = (ni->mrec->flags & MFT_RECORD_IS_DIRECTORY) != 0;
	ntfs_inode_close(ni);
	return is_dir ? 1 : 0;
}

/*
 * Whether the entry is a directory: 1 yes, 0 no, -1 the walk fails.
 *
 * ntfs_readdir() gives DT_DIR for a plain directory. For an entry with the reparse or system
 * attribute it opens the inode and answers DT_LNK or DT_REPARSE (a junction or symbolic link,
 * which can still be a directory with an index of its own), or DT_UNKNOWN. DT_UNKNOWN is what
 * it says when the record cannot be opened, but also, normally, for the view indexes in $Extend
 * ($ObjId, $Quota, $Reparse), which are not directories. So for all three the record decides: it
 * must open (else the walk fails, the volume cannot be said to have no more names); a record with
 * MFT_RECORD_IS_DIRECTORY is queued and its on-disk index walked, never the reparse target;
 * anything else is a leaf.
 *
 * Every other type that is not DT_DIR (REG, FIFO, SOCK, BLK, CHR) comes from the parent's key,
 * not from the record: a key without the I30 bit gives REG, and a key with the system attribute
 * gives the Interix types from the record's $DATA whatever its flags. For these the record
 * decides too, through the map of mft_dirs() (T-M7-61, M7-F01): a record marked there is queued,
 * whatever the key says.
 */
static int entry_is_dir(scan *s, MFT_REF mref, unsigned dt_type)
{
	if (dt_type == NTFS_DT_DIR)
		return 1;
	if (dt_type == NTFS_DT_UNKNOWN || dt_type == NTFS_DT_LNK || dt_type == NTFS_DT_REPARSE) {
		int is_dir = opened_is_dir(s, MREF(mref));

		if (is_dir != 0)
			return is_dir;
	}
	return dir_record(s, MREF(mref)) ? 1 : 0;
}

/*
 * Note a directory reached by a DOS name; it is queued after the listing (flush_dos()). Memory is
 * bounded like the directory table: a record already queued, or already noted in this listing, is
 * not noted again (so a crafted index with millions of DOS keys for one record costs nothing),
 * at most MAX_DIRS - ndirs notes, and their names count with the arena against MAX_ARENA_UNITS.
 * A record number beyond $MFT cannot be opened: the walk fails, as it does when such a record is
 * queued from a Win32 name.
 */
static bool note_dos(scan *s, uint64_t rec, const uint16_t *name, size_t len)
{
	dos_dir *d;

	if (rec >= s->dirmap_recs)
		return false;
	if (seen_has(s, rec))
		return true; /* queued already, under some name */
	if (!s->dosmap && !(s->dosmap = calloc((size_t)(s->dirmap_recs / 8 + 1), 1)))
		return false;
	if (s->dosmap[rec >> 3] & (1u << (rec & 7)))
		return true; /* noted already in this listing */
	if (s->ndirs + s->ndos >= MAX_DIRS || s->arena_len + s->dosname_len + len > MAX_ARENA_UNITS)
		return false;
	if (s->ndos == s->cap_dos) {
		size_t ncap = s->cap_dos ? s->cap_dos * 2 : 16;
		dos_dir *n = realloc(s->dos, ncap * sizeof(*n));

		if (!n)
			return false;
		s->dos = n;
		s->cap_dos = ncap;
	}
	if (s->dosname_len + len > s->dosname_cap) {
		size_t ncap = s->dosname_cap ? s->dosname_cap * 2 : 1024;
		uint16_t *n;

		while (ncap < s->dosname_len + len)
			ncap *= 2;
		n = realloc(s->dosname, ncap * sizeof(*n));
		if (!n)
			return false;
		s->dosname = n;
		s->dosname_cap = ncap;
	}
	s->dosmap[rec >> 3] |= (uint8_t)(1u << (rec & 7));
	d = &s->dos[s->ndos++];
	d->rec = rec;
	d->name_off = (uint32_t)s->dosname_len;
	d->name_len = (uint16_t)len;
	memcpy(s->dosname + s->dosname_len, name, len * sizeof(*name));
	s->dosname_len += len;
	return true;
}

/*
 * Queue the DOS-named directories of the directory just listed. After the listing, so that a
 * directory that also has a Win32 or POSIX name is queued once, under that name (`seen` drops the
 * second one); a directory with only a DOS name is queued under it, the name a path uses to reach it.
 */
static bool flush_dos(scan *s)
{
	size_t i;

	for (i = 0; i < s->ndos; i++) {
		const dos_dir *d = &s->dos[i];

		s->dosmap[d->rec >> 3] &= (uint8_t)~(1u << (d->rec & 7));
		if (!add_dir(s, d->rec, (uint32_t)s->cur, s->dosname + d->name_off, d->name_len))
			return false;
	}
	s->ndos = 0;
	s->dosname_len = 0;
	return true;
}

/* ---- the entries of the root --------------------------------------------- */

static void drop_root(scan *s)
{
	free(s->root);
	free(s->rootname);
	s->root = NULL;
	s->rootname = NULL;
	s->nroot = s->cap_root = s->rootname_len = s->rootname_cap = 0;
	s->keep_root = false;
}

/* Too many entries, or no memory: keep none, the walk reads the root again. */
static void lose_root(scan *s)
{
	drop_root(s);
	s->root_lost = true;
}

/* Keep an entry for the walk. */
static void keep_entry(scan *s, const ntfschar *name, size_t len, int name_type, MFT_REF mref,
		       unsigned dt_type)
{
	root_ent *e;

	if (s->nroot >= MAX_DIRS || s->rootname_len + len > MAX_ARENA_UNITS) {
		lose_root(s);
		return;
	}
	if (s->nroot == s->cap_root) {
		size_t ncap = s->cap_root ? s->cap_root * 2 : 256;
		root_ent *n = realloc(s->root, ncap * sizeof(*n));

		if (!n) {
			lose_root(s);
			return;
		}
		s->root = n;
		s->cap_root = ncap;
	}
	if (s->rootname_len + len > s->rootname_cap) {
		size_t ncap = s->rootname_cap ? s->rootname_cap * 2 : 4096; /* len is at most 255 */
		ntfschar *n = realloc(s->rootname, ncap * sizeof(*n));

		if (!n) {
			lose_root(s);
			return;
		}
		s->rootname = n;
		s->rootname_cap = ncap;
	}
	e = &s->root[s->nroot++];
	e->mref = mref;
	e->name_off = (uint32_t)s->rootname_len;
	e->dt_type = dt_type;
	e->name_len = (uint8_t)len;
	e->name_type = (uint8_t)name_type;
	memcpy(s->rootname + s->rootname_len, name, len * sizeof(*name));
	s->rootname_len += len;
}

/* ---- the listing callback ------------------------------------------------ */

/*
 * An entry of the root for check 5: hiberfil.sys in the root directory, any case, in every
 * namespace. It must find every file that ntfs_volume_check_hiberfile() finds (volmark and the
 * engine use it): that one looks the name up by collation in the root index whatever namespace the
 * entry has, so a DOS (8.3) name counts here too (T-M7-18). Its lookup is case sensitive on a mount
 * without ignore_case; this check ignores case, so it finds more, never less. A record with a Win32
 * and a DOS name is one candidate, not two.
 *
 * The names and the directories are for the walk, which comes later or never: the time can run out
 * first. So an entry that ntfs_readdir() could not give a type (it opens the record of an entry with
 * the reparse or system attribute, see entry_is_dir()) is judged here, and the walk does not open it
 * again. The listing goes on: a hibernation file behind a damaged entry comes first.
 */
static void check5_entry(scan *s, const ntfschar *name, size_t len, int name_type, MFT_REF mref,
			 unsigned dt_type)
{
	unsigned k = 0;

	if (s->walk && dt_type == NTFS_DT_UNKNOWN) {
		int is_dir = opened_is_dir(s, MREF(mref));

		if (is_dir < 0)
			s->root_bad = true;
		else
			dt_type = is_dir ? NTFS_DT_DIR : NTFS_DT_REG;
	}
	if (s->keep_root)
		keep_entry(s, name, len, name_type, mref, dt_type);
	if (len != sizeof(hiberfile_name) - 1 ||
	    !ntfs_names_are_equal(name, len, s->hibname, sizeof(hiberfile_name) - 1, IGNORE_CASE,
				  s->vol->upcase, s->vol->upcase_len))
		return;
	while (k < s->nhib && s->hib[k] != MREF(mref))
		k++;
	if (k < s->nhib)
		; /* the other name of a record that is listed already */
	else if (s->nhib < MAX_HIBER_CANDIDATES)
		s->hib[s->nhib++] = MREF(mref);
	else
		s->hib_overflow = true;
}

/* An entry of the directory s->cur for check 5a. False: it is damaged, or a limit was met. */
static bool walk_entry(scan *s, const uint16_t *u, size_t len, int name_type, MFT_REF mref,
		       unsigned dt_type)
{
	int is_dir;

	/*
	 * A DOS name is the short alias of a Win32 name (or of nothing, on a crafted volume). It is
	 * not a name a user sees: the worker's readdir never lists it, so it is not counted in
	 * names_seen and not compared by check 5a. But a path that names it opens the record (the
	 * engine's lookup collates without a namespace filter), so a directory reached only by its
	 * DOS name is walked (T-M7-61): noted here, queued after the listing.
	 */
	if (name_type == FILE_NAME_DOS) {
		is_dir = entry_is_dir(s, mref, dt_type);
		return is_dir == 0 || (is_dir > 0 && note_dos(s, MREF(mref), u, len));
	}

	s->r->names_seen++;
	if (ntfsmac_nfc_is_normalized(u, len) == 0) {
		names_result *r = s->r;

		if (r->nonnfc_count < UINT32_MAX)
			r->nonnfc_count++;
		if (r->path_count < NTFSMAC_PROBE_MAX_NONNFC_PATHS)
			build_path(s, s->cur, u, len, r->paths[r->path_count++]);
	}

	/* Which entries are directories: the record decides, see entry_is_dir(). */
	is_dir = entry_is_dir(s, mref, dt_type);
	return is_dir == 0 || (is_dir > 0 && add_dir(s, MREF(mref), (uint32_t)s->cur, u, len));
}

/* One entry of the directory s->cur, for check 5 or for the walk. False: the walk fails. */
static bool take_entry(scan *s, const ntfschar *name, int name_len, int name_type, MFT_REF mref,
		       unsigned dt_type)
{
	uint16_t u[NTFSMAC_NFC_MAX_UNITS];
	int i;

	if (name_len <= 0 || name_len > (int)NTFSMAC_NFC_MAX_UNITS)
		return true; /* the library never delivers these; nothing to compare */
	for (i = 0; i < name_len; i++)
		u[i] = le16_to_cpu(name[i]);
	if ((name_len == 1 && u[0] == '.') || (name_len == 2 && u[0] == '.' && u[1] == '.'))
		return true; /* the "." and ".." entries ntfs_readdir() makes up */

	if (!s->check5)
		return walk_entry(s, u, (size_t)name_len, name_type, mref, dt_type);
	check5_entry(s, name, (size_t)name_len, name_type, mref, dt_type);
	return true;
}

/*
 * Whether fill() gets no more names from the index block (or index root) that holds this one. `name`
 * points into it: the volume is case sensitive (see names_scan()), so ntfs_readdir() makes no copy. The
 * library has checked the chain of entries before it gave the first name (ntfs_ie_stream_inconsistent()):
 * every step stays inside, and an end entry closes the chain. An entry for the root directory itself is
 * not given to fill().
 */
static bool last_in_block(const ntfschar *name)
{
	const char *e = (const char *)name - offsetof(INDEX_ENTRY, key.file_name.file_name);
	const INDEX_ENTRY *ie;

	do {
		e += le16_to_cpu(((const INDEX_ENTRY *)(const void *)e)->length);
		ie = (const INDEX_ENTRY *)(const void *)e;
	} while (!(ie->ie_flags & INDEX_ENTRY_END) && MREF_LE(ie->indexed_file) == FILE_root);
	return (ie->ie_flags & INDEX_ENTRY_END) != 0;
}

/*
 * Whether ntfs_readdir() may still read an index block after the one (or the index root) with the entry at
 * `pos`. If not, the directory was listed to its end, and the time does not matter for it: check 5 has
 * its answer when the root was listed, however late. `pos` is the offset in the index root, or the record
 * size plus the offset in the index allocation. Both attributes are open in ntfs_readdir(), so their
 * records are in memory. Blocks at the end that the index bitmap says are free count as blocks to come.
 */
static bool block_follows(const scan *s, s64 pos)
{
	ntfs_attr *na = ntfs_attr_open(s->dir, AT_INDEX_ALLOCATION, NTFS_INDEX_I30, 4);
	s64 size, bs;
	INDEX_ROOT *ir;

	if (!na)
		return errno != ENOENT; /* a small directory: all of it is in the index root */
	size = na->data_size;
	ntfs_attr_close(na);
	if (pos < s->vol->mft_record_size)
		return size > 0;
	ir = ntfs_attr_readall(s->dir, AT_INDEX_ROOT, NTFS_INDEX_I30, 4, NULL);
	if (!ir)
		return true;
	bs = le32_to_cpu(ir->index_block_size); /* ntfs_readdir() has judged it: not 0 */
	free(ir);
	pos -= s->vol->mft_record_size;
	return pos - pos % bs + bs < size;
}

/*
 * The callback of ntfs_readdir(). The clock is looked at only between index blocks, after the last name
 * of one (or of the index root) when another one can follow: the block was read, so all that it says about
 * the volume counts (see the top). The work after the time has run out is thus one block of at most 4096
 * bytes (the library takes no larger one), which is at most 45 names; the record of a name with the system
 * or reparse attribute is opened for it. `pos` is 0 or 1 for "." and "..", which are in no block.
 */
static int fill(void *ctx, const ntfschar *name, const int name_len, const int name_type,
		const s64 pos, const MFT_REF mref, const unsigned dt_type)
{
	scan *s = ctx;
	step st;

	if (!take_entry(s, name, name_len, name_type, mref, dt_type)) {
		s->stop = STEP_FAILED;
	} else if (pos > 1 && last_in_block(name)) {
		st = check_time(s);
		if (st != STEP_DONE && block_follows(s, pos))
			s->stop = st;
	}
	return s->stop == STEP_DONE ? 0 : -1;
}

/* ---- hiberfil.sys -------------------------------------------------------- */

static int hiber_rank(ntfsmac_probe_hiberfile h)
{
	switch (h) {
	case NTFSMAC_PROBE_HIBERFILE_HIBERNATED:
		return 3;
	case NTFSMAC_PROBE_HIBERFILE_UNREADABLE:
		return 2;
	case NTFSMAC_PROBE_HIBERFILE_INACTIVE:
		return 1;
	default:
		return 0;
	}
}

static void hiber_note(names_result *r, ntfsmac_probe_hiberfile h, uint32_t reasons)
{
	if (hiber_rank(h) > hiber_rank(r->hiberfile))
		r->hiberfile = h;
	r->hiber_reasons |= reasons;
}

/*
 * The header rule of ntfs_volume_check_hiberfile(): fewer than 4096 bytes, or
 * `hibr`/`HIBR`, is hibernated; the probe also treats `wake`/`WAKE` (a resume
 * in progress) as hibernated, and so is any other non-zero value in the first
 * four bytes (an unknown signature, F-05; the engine's own comment says "all
 * header bytes are zero" for the safe case but it only tests `hibr`/`HIBR`).
 * Only four zero bytes make an inactive file.
 */
static void hiber_eval(scan *s, uint64_t rec)
{
	names_result *r = s->r;
	ntfs_inode *ni;
	ntfs_attr *na;
	char buf[HIBER_HEADER];
	s64 got;

	ni = ntfs_inode_open(s->vol, MK_MREF(rec, 0));
	if (!ni) {
		hiber_note(r, NTFSMAC_PROBE_HIBERFILE_UNREADABLE,
			   NTFSMAC_PROBE_REASON_BIT(NTFSMAC_PROBE_REASON_HIBER_UNREADABLE));
		return;
	}
	na = ntfs_attr_open(ni, AT_DATA, AT_UNNAMED, 0);
	if (!na) {
		hiber_note(r, NTFSMAC_PROBE_HIBERFILE_UNREADABLE,
			   NTFSMAC_PROBE_REASON_BIT(NTFSMAC_PROBE_REASON_HIBER_UNREADABLE));
		ntfs_inode_close(ni);
		return;
	}
	got = ntfs_attr_pread(na, 0, HIBER_HEADER, buf);
	if (got < 0) {
		hiber_note(r, NTFSMAC_PROBE_HIBERFILE_UNREADABLE,
			   NTFSMAC_PROBE_REASON_BIT(NTFSMAC_PROBE_REASON_HIBER_UNREADABLE));
	} else if (got < HIBER_HEADER) {
		hiber_note(r, NTFSMAC_PROBE_HIBERFILE_HIBERNATED,
			   NTFSMAC_PROBE_REASON_BIT(NTFSMAC_PROBE_REASON_HIBER_SHORT));
	} else if (!memcmp(buf, "hibr", 4) || !memcmp(buf, "HIBR", 4)) {
		hiber_note(r, NTFSMAC_PROBE_HIBERFILE_HIBERNATED,
			   NTFSMAC_PROBE_REASON_BIT(NTFSMAC_PROBE_REASON_HIBER_SIGNATURE));
	} else if (!memcmp(buf, "wake", 4) || !memcmp(buf, "WAKE", 4)) {
		hiber_note(r, NTFSMAC_PROBE_HIBERFILE_HIBERNATED,
			   NTFSMAC_PROBE_REASON_BIT(NTFSMAC_PROBE_REASON_HIBER_WAKE));
	} else if (buf[0] != 0 || buf[1] != 0 || buf[2] != 0 || buf[3] != 0) {
		/* Not zeros and not a signature above: unknown, so not inactive (F-05). */
		hiber_note(r, NTFSMAC_PROBE_HIBERFILE_HIBERNATED,
			   NTFSMAC_PROBE_REASON_BIT(NTFSMAC_PROBE_REASON_HIBER_SIGNATURE));
	} else {
		hiber_note(r, NTFSMAC_PROBE_HIBERFILE_INACTIVE, 0);
	}
	ntfs_attr_close(na);
	ntfs_inode_close(ni);
}

/* ---- the walk ------------------------------------------------------------ */

/* List directory s->cur through fill(). Not STEP_DONE: it was not listed to its end. */
static step list_dir(scan *s)
{
	int rc;
	step st = check_time(s);

	if (st != STEP_DONE)
		return st;
	s->stop = STEP_DONE;
	rc = read_dir(s, s->dirs[s->cur].rec, fill);
	if (rc < 0)
		return STEP_FAILED;
	/* ntfs_readdir() ends at the first entry that fill() refuses, so `stop` is the cause; an
	 * error without it is a read error or damage. */
	if (s->stop != STEP_DONE)
		return s->stop;
	return rc == 0 && flush_dos(s) ? STEP_DONE : STEP_FAILED;
}

/*
 * The root for the walk: the entries kept by check 5, as ntfs_readdir() gave them. They are in no block
 * any more. The clock is looked at now and then: the entries that are left are judged in memory
 * (only_the_time()), and check 5 has judged those that need a read.
 */
static step list_kept_root(scan *s)
{
	size_t k;
	step st = check_time(s);

	if (st != STEP_DONE)
		return st;
	for (k = 0; k < s->nroot; k++) {
		const root_ent *e = &s->root[k];

		if (!take_entry(s, s->rootname + e->name_off, e->name_len, e->name_type, e->mref, e->dt_type))
			return STEP_FAILED;
		if ((k & 0xFFu) == 0xFFu && (st = check_time(s)) != STEP_DONE)
			return st;
	}
	drop_root(s);
	return flush_dos(s) ? STEP_DONE : STEP_FAILED;
}

/* Check 5: list the root and look into every hiberfil.sys. False: the root could not be listed. */
static bool check_hiberfile(scan *s)
{
	names_result *r = s->r;
	bool listed;
	unsigned k;

	s->check5 = true;
	listed = list_dir(s) == STEP_DONE;
	s->check5 = false;
	if (!listed)
		return false;
	r->hiberfile = NTFSMAC_PROBE_HIBERFILE_ABSENT;
	r->hiber_records = s->nhib;
	if (s->hib_overflow)
		hiber_note(r, NTFSMAC_PROBE_HIBERFILE_UNREADABLE,
			   NTFSMAC_PROBE_REASON_BIT(NTFSMAC_PROBE_REASON_HIBER_UNREADABLE));
	for (k = 0; k < s->nhib; k++)
		hiber_eval(s, s->hib[k]);
	return true;
}

/* A directory that the walk has still to list, and whose record was read already: it is not one. */
static bool known_bad_dir(const scan *s, uint64_t rec)
{
	return rec >= s->dirmap_recs || (rec < s->mft_read && !dir_record(s, rec));
}

/*
 * The time has run out: is that all? The rule is at the top of this file. The steps have judged
 * every entry that they came to; this judges the rest of what was read:
 *   - the records of the $MFT pass: none in use is damaged, as far as mft_dirs() can say;
 *   - every directory that is known by a name and was not listed yet (queued, noted under a DOS
 *     name, or an entry of the root that the walk had not come to): its record, if the pass has read
 *     it, is a directory in use, and it is inside $MFT. If not, ntfs_inode_open() or ntfs_readdir()
 *     would refuse it, and the walk would have failed there;
 *   - the entries of the root were not lost before the walk could judge them.
 * In memory only: no read, and no clock.
 */
static bool only_the_time(const scan *s)
{
	size_t i;

	if (s->bad_record || (s->root_lost && s->cur == 0))
		return false;
	for (i = s->cur; i < s->ndirs; i++)
		if (known_bad_dir(s, s->dirs[i].rec))
			return false;
	for (i = 0; i < s->ndos; i++)
		if (known_bad_dir(s, s->dos[i].rec))
			return false;
	for (i = 0; i < s->nroot; i++)
		if (s->root[i].dt_type == NTFS_DT_DIR && known_bad_dir(s, MREF(s->root[i].mref)))
			return false;
	return true;
}

void names_scan(ntfs_volume *vol, int64_t budget_ms, uint32_t reasons, names_result *r)
{
	scan s;
	unsigned i;
	step st = STEP_FAILED;

	memset(&s, 0, sizeof(s));
	memset(r, 0, sizeof(*r));
	r->hiberfile = NTFSMAC_PROBE_HIBERFILE_UNREADABLE; /* until the root has been listed */
	s.vol = vol;
	s.r = r;
	s.budget_ms = budget_ms < 0 ? NTFSMAC_PROBE_DEFAULT_SCAN_BUDGET_MS : budget_ms;
	if (clock_gettime(CLOCK_MONOTONIC, &s.t0) != 0)
		goto out;
	for (i = 0; i < sizeof(hiberfile_name) - 1; i++)
		s.hibname[i] = cpu_to_le16((u16)hiberfile_name[i]);
	/* A volume that is not what ntfs_device_mount() leaves would hide names. */
	if (!NVolCaseSensitive(vol) || !NVolShowHidFiles(vol) || !NVolShowSysFiles(vol))
		goto out;
	s.walk = s.keep_root = !probe_repairs_refused(reasons);
	if (!add_dir(&s, FILE_root, UINT32_MAX, NULL, 0) || !check_hiberfile(&s))
		goto out;
	if (probe_repairs_refused(reasons | r->hiber_reasons)) {
		r->left_out = true;
		goto out;
	}
	/*
	 * An entry of the root that is damaged, so that nobody can say what it is: the answer of check 5
	 * is not trusted either. The walk could only fail at it, so it ends here, with the same result
	 * whatever the time is.
	 */
	if (s.root_bad) {
		r->hiberfile = NTFSMAC_PROBE_HIBERFILE_UNREADABLE;
		goto out;
	}
	/* Without the map no entry can be called a file, so check 5a cannot finish. */
	st = mft_dirs(&s);
	if (st != STEP_DONE)
		goto out;

	for (s.cur = 0; s.cur < s.ndirs; s.cur++) {
		st = s.cur == 0 && s.keep_root ? list_kept_root(&s) : list_dir(&s);
		if (st != STEP_DONE) {
			/* The same for an entry that failed only now. Not so when only the time ran out. */
			if (s.cur == 0 && st != STEP_LATE)
				r->hiberfile = NTFSMAC_PROBE_HIBERFILE_UNREADABLE;
			goto out;
		}
		r->dirs_listed++;
	}
	r->complete = orphan_dirs(&s); /* `st` stays STEP_DONE: out of time there is a failure, see it */
out:
	r->timed_out = st == STEP_LATE && only_the_time(&s);
	if (!r->complete && r->hiberfile == NTFSMAC_PROBE_HIBERFILE_UNREADABLE)
		r->hiber_reasons |= NTFSMAC_PROBE_REASON_BIT(NTFSMAC_PROBE_REASON_HIBER_UNREADABLE);
	free(s.dirs);
	free(s.arena);
	free(s.seen);
	free(s.dirmap);
	free(s.dos);
	free(s.dosname);
	free(s.dosmap);
	drop_root(&s);
}

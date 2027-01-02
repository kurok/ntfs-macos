/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Output of the CLI (T-M4-04). Everything printed goes through
 * ntfsmac_cli_print_safe(), so no byte of a reply can act on the terminal.
 */
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "cli.h"
#include "doctor_words.h"
#include "json.h"
#include "ntfsmac/label_cp.h"
#include "reason_text.h"

/* ------------------------------------------------------------------ */
/* Safe printing                                                       */
/* ------------------------------------------------------------------ */

/*
 * Code points that can change how a terminal shows text, so they are escaped:
 *   U+0080..U+009F        C1 controls
 *   U+061C                Arabic letter mark
 *   U+200B..U+200F        zero-width space and joiners, left and right marks
 *   U+2028, U+2029        line and paragraph separators
 *   U+202A..U+202E        bidirectional embeddings and overrides
 *   U+2066..U+2069        bidirectional isolates
 *   U+FEFF                zero-width no-break space (byte order mark)
 */
static bool risky_sequence(const unsigned char *s, size_t n)
{
	if (n == 2 && s[0] == 0xC2 && s[1] >= 0x80 && s[1] <= 0x9F)
		return true;
	if (n == 2 && s[0] == 0xD8 && s[1] == 0x9C)
		return true;
	if (n == 3 && s[0] == 0xE2) {
		/* U+200B..U+200F, U+2028, U+2029, U+202A..U+202E */
		if (s[1] == 0x80 && ((s[2] >= 0x8B && s[2] <= 0x8F) || (s[2] >= 0xA8 && s[2] <= 0xAE)))
			return true;
		/* U+2066..U+2069 */
		if (s[1] == 0x81 && s[2] >= 0xA6 && s[2] <= 0xA9)
			return true;
	}
	if (n == 3 && s[0] == 0xEF && s[1] == 0xBB && s[2] == 0xBF)
		return true;
	return false;
}

static size_t emit(FILE *f, const char *str)
{
	const unsigned char *s = (const unsigned char *)str;
	const unsigned char *end;
	size_t cols = 0;

	if (str == NULL)
		return 0; /* nothing to show */
	end = s + strlen(str);
	while (s < end) {
		uint32_t cp;
		size_t n = *s < 0x80 ? 1 : ntfsmac_utf8_decode(s, (size_t)(end - s), &cp);
		size_t i;

		if (n == 1 && *s >= 0x20 && *s != 0x7F) {
			if (f != NULL)
				fputc(*s, f);
			cols++;
			s++;
		} else if (n >= 2 && !risky_sequence(s, n)) {
			for (i = 0; i < n && f != NULL; i++)
				fputc(s[i], f);
			cols++;
			s += n;
		} else {
			/* control byte, DEL, invalid UTF-8, C1, bidi or invisible control: show each byte */
			size_t k = n == 0 ? 1 : n;

			for (i = 0; i < k; i++) {
				if (f != NULL)
					fprintf(f, "\\x%02X", s[i]);
				cols += 4;
			}
			s += k;
		}
	}
	return cols;
}

size_t ntfsmac_cli_print_safe(FILE *f, const char *str)
{
	return emit(f, str);
}

/* Columns of `str` as ntfsmac_cli_print_safe() would write them. */
static size_t safe_width(const char *str)
{
	return emit(NULL, str);
}

static void pad(FILE *f, size_t from, size_t to)
{
	for (; from < to; from++)
		fputc(' ', f);
}

/* ------------------------------------------------------------------ */
/* Generic dump                                                        */
/* ------------------------------------------------------------------ */

static bool is_scalar(const json_node *n)
{
	return n->type != JSON_ARRAY && n->type != JSON_OBJECT;
}

static void print_scalar(FILE *f, const json_node *n)
{
	switch (n->type) {
	case JSON_BOOL:
		fputs(n->boolean ? "yes" : "no", f);
		break;
	case JSON_NULL:
		fputs("-", f);
		break;
	default:
		ntfsmac_cli_print_safe(f, n->text);
		break;
	}
}

/* A value of a "reason" or "reason_codes" member: code and text if we know the code. */
static void print_reason(FILE *f, const json_node *n, const char *indent)
{
	const char *text = n->type == JSON_STRING ? ntfsmac_cli_reason_text(n->text) : NULL;

	fputs(indent, f);
	print_scalar(f, n);
	if (text != NULL)
		fprintf(f, ": %s", text);
	fputc('\n', f);
}

/* `skip`: a member of `n` itself that is not shown (NULL: none). */
static void dump_skip(FILE *f, const json_node *n, unsigned depth, const char *skip)
{
	char indent[40], indent2[44], tbuf[NTFSMAC_CLI_TEXT_MAX];
	const json_node *c;
	unsigned k;

	for (k = 0; k < depth * 2 && k < sizeof indent - 1; k++)
		indent[k] = ' ';
	indent[k] = '\0';
	snprintf(indent2, sizeof indent2, "%s  ", indent);

	for (c = n->first; c != NULL; c = c->next) {
		bool reason_key = c->key != NULL && strcmp(c->key, "reason") == 0;
		bool reasons_key = c->key != NULL && strcmp(c->key, "reason_codes") == 0;

		if (n->type == JSON_OBJECT && c->key != NULL && strcmp(c->key, "ok") == 0 &&
		    depth == 0)
			continue; /* the exit status says it */
		if (skip != NULL && c->key != NULL && strcmp(c->key, skip) == 0)
			continue;
		if (reasons_key && c->type == JSON_ARRAY) {
			const json_node *r;

			if (c->first == NULL) {
				fprintf(f, "%sreason_codes: none\n", indent);
				continue;
			}
			fprintf(f, "%sreason_codes:\n", indent);
			for (r = c->first; r != NULL; r = r->next)
				print_reason(f, r, indent2);
			continue;
		}
		if (n->type == JSON_OBJECT) {
			fputs(indent, f);
			ntfsmac_cli_print_safe(f, c->key);
			fputc(':', f);
		} else {
			fprintf(f, "%s-", indent);
		}
		if (is_scalar(c)) {
			fputc(' ', f);
			if (reason_key && c->type == JSON_STRING &&
			    ntfsmac_cli_reason_text(c->text) != NULL) {
				print_scalar(f, c);
				fprintf(f, ": %s", ntfsmac_cli_reason_text(c->text));
			} else if (reason_key && c->type == JSON_STRING &&
				   ntfsmac_cli_vreason_text(c->text, tbuf, sizeof tbuf) != NULL) {
				print_scalar(f, c);
				fprintf(f, ": %s", tbuf);
			} else {
				print_scalar(f, c);
			}
			fputc('\n', f);
		} else if (c->first == NULL) {
			fputs(c->type == JSON_ARRAY ? " none\n" : " {}\n", f);
		} else if (c->type == JSON_ARRAY && is_scalar(c->first)) {
			const json_node *e;

			fputc(' ', f);
			for (e = c->first; e != NULL; e = e->next) {
				if (e != c->first)
					fputs(", ", f);
				print_scalar(f, e);
			}
			fputc('\n', f);
		} else {
			fputc('\n', f);
			dump_skip(f, c, depth + 1, NULL);
		}
	}
}

/* ------------------------------------------------------------------ */
/* list: a table                                                       */
/* ------------------------------------------------------------------ */

static const char *const list_cols[] = {"bsd", "label", "state", "mount", "mountpoint", "reason"};
#define LIST_NCOLS (sizeof list_cols / sizeof list_cols[0])
#define LIST_COL_MAX 40u

static const char *cell(const json_node *vol, const char *key)
{
	const json_node *m = json_member(vol, key);

	if (m == NULL || m->type != JSON_STRING)
		return "-";
	return m->text[0] != '\0' ? m->text : "-";
}

/*
 * Under the table, one line per reason that needs only a wait (T-M7-23: no_console_user) or that
 * ntfsmac can repair (T-M7-141: mirror_split), each reason once. The columns stay as they are: a note
 * line starts with the token and a colon, so it never matches a BSD name or a label in column 1 or 2 of
 * a script that reads the table.
 */
static void list_notes(FILE *f, const json_node *vols)
{
	const json_node *v, *u;

	for (v = vols->first; v != NULL; v = v->next) {
		const char *r = v->type == JSON_OBJECT ? json_member_str(v, "reason") : NULL;
		char text[NTFSMAC_CLI_TEXT_MAX];
		bool seen = false;

		/* no reason is never noted; the test for NULL is for the analyzer, which does not see the other file */
		if (r == NULL || !ntfsmac_report_reason_noted(r) ||
		    ntfsmac_cli_vreason_text(r, text, sizeof text) == NULL)
			continue;
		for (u = vols->first; u != v && !seen; u = u->next) {
			const char *ur = u->type == JSON_OBJECT ? json_member_str(u, "reason") : NULL;

			seen = ur != NULL && strcmp(ur, r) == 0;
		}
		if (!seen)
			fprintf(f, "%s: %s\n", r, text);
	}
}

static void render_list(FILE *f, const json_node *root)
{
	const json_node *vols = json_member(root, "volumes");
	const json_node *v;
	size_t width[LIST_NCOLS];
	size_t i;

	if (vols == NULL || vols->type != JSON_ARRAY || vols->first == NULL) {
		fputs("No NTFS volumes.\n", f);
		return;
	}
	for (i = 0; i < LIST_NCOLS; i++)
		width[i] = strlen(list_cols[i]);
	for (v = vols->first; v != NULL; v = v->next) {
		if (v->type != JSON_OBJECT)
			continue;
		for (i = 0; i < LIST_NCOLS; i++) {
			size_t w = safe_width(cell(v, list_cols[i]));

			if (w > width[i])
				width[i] = w > LIST_COL_MAX ? LIST_COL_MAX : w;
		}
	}
	for (i = 0; i < LIST_NCOLS; i++) {
		const char *h = list_cols[i];
		size_t k;

		for (k = 0; h[k] != '\0'; k++)
			fputc(h[k] >= 'a' && h[k] <= 'z' ? h[k] - 'a' + 'A' : h[k], f);
		if (i + 1 < LIST_NCOLS)
			pad(f, k, width[i] + 2);
	}
	fputc('\n', f);
	for (v = vols->first; v != NULL; v = v->next) {
		if (v->type != JSON_OBJECT)
			continue;
		for (i = 0; i < LIST_NCOLS; i++) {
			size_t w = ntfsmac_cli_print_safe(f, cell(v, list_cols[i]));

			if (i + 1 < LIST_NCOLS)
				pad(f, w, width[i] + 2);
		}
		fputc('\n', f);
	}
	list_notes(f, vols);
}

/* ------------------------------------------------------------------ */
/* doctor: one line per finding, with the text of its code             */
/* ------------------------------------------------------------------ */

/* The number of a JSON number member, 0 if absent or not a number. */
static long number_of(const json_node *obj, const char *key)
{
	const json_node *m = json_member(obj, key);
	char *end;
	long v;

	if (m == NULL || m->type != JSON_NUMBER || m->text == NULL)
		return 0;
	v = strtol(m->text, &end, 10);
	return *end == '\0' ? v : 0;
}

/* The `busy_pid` of a reply: a JSON integer in 1..INT_MAX, else 0 (no pid is shown). */
static long pid_of(const json_node *obj)
{
	const json_node *m = json_member(obj, "busy_pid");
	char *end;
	long v;

	if (m == NULL || m->type != JSON_NUMBER || m->text == NULL)
		return 0;
	errno = 0;
	v = strtol(m->text, &end, 10);
	if (errno != 0 || end == m->text || *end != '\0' || v < 1 || v > INT_MAX)
		return 0;
	return v;
}

void ntfsmac_cli_print_setup(FILE *f, const ntfsmac_setup_result *setup)
{
	size_t i;

	for (i = 0; i < NTFSMAC_SETUP_COUNT; i++) {
		char buf[256];
		const ntfsmac_setup_result *r = &setup[i];
		const char *text = r->from_daemon ? NULL : ntfsmac_cli_setup_text((ntfsmac_setup_cond)i, r, buf, sizeof buf);

		if (text == NULL)
			continue;
		fprintf(f, "%s: ", r->answer == NTFSMAC_SETUP_YES ? "ok" : r->answer == NTFSMAC_SETUP_NO ? "problem" : "unknown");
		ntfsmac_cli_print_safe(f, text);
		fputc('\n', f);
	}
}

/*
 * False if the reply has no findings array in the shape the daemon sends (then dump_skip() shows it). `setup` may be
 * NULL.
 */
static bool render_doctor(FILE *f, const json_node *root, const ntfsmac_setup_result *setup)
{
	const json_node *arr = json_member(root, "findings");
	const json_node *c;

	if (arr == NULL || arr->type != JSON_ARRAY)
		return false;
	for (c = arr->first; c != NULL; c = c->next) { /* the shape first, so nothing is half printed */
		const json_node *okm = c->type == JSON_OBJECT ? json_member(c, "ok") : NULL;

		if (okm == NULL || okm->type != JSON_BOOL || number_of(c, "code") < 1 || number_of(c, "code") > 1000)
			return false;
	}
	for (c = arr->first; c != NULL; c = c->next) {
		bool ok = json_member(c, "ok")->boolean;
		long code = number_of(c, "code");
		long value = number_of(c, "value");
		char buf[256];
		const ntfsmac_doctor_finding df = {(int)code, ok, value};
		const char *text, *cause = json_member_str(c, "cause");
		bool unsure;

		if (cause == NULL) /* an older daemon sends only the number */
			cause = ntfsmac_report_doctor_cause(&df);
		/* what could not be found out is not a good result (disk_access) */
		unsure = ok && cause != NULL && strcmp(cause, "not_determined") == 0;
		if (unsure && code == NTFSMAC_DOCTOR_DISK_ACCESS)
			value = NTFSMAC_ACCESS_UNKNOWN; /* the word counts, not a number of a newer daemon */

		/* the daemon looks for no kernel extension: its "no other driver" does not stand when one was found */
		if (ok && code == NTFSMAC_CLI_DOCTOR_CONFLICT_NONE && setup != NULL &&
		    setup[NTFSMAC_SETUP_CONFLICT_NONE].answer != NTFSMAC_SETUP_YES)
			continue;
		text = ntfsmac_cli_doctor_text((int)code, ok, value, buf, sizeof buf);
		if (text == NULL && ok)
			continue; /* a finding of a newer daemon that is no problem (ADR-030, rule 2) */
		fprintf(f, "%s: ", !ok ? "problem" : unsure ? "unknown" : "ok");
		if (text != NULL) {
			ntfsmac_cli_print_safe(f, text);
		} else { /* its name says more than its number */
			const char *name = json_member_str(c, "name");

			fprintf(f, "finding %ld", code);
			if (name != NULL && strcmp(name, "unknown") != 0) {
				fputs(", ", f);
				ntfsmac_cli_print_safe(f, name);
			}
			fprintf(f, " (value %ld)", value);
		}
		fputc('\n', f);
	}
	return true;
}

/* ------------------------------------------------------------------ */
/* Entry point                                                         */
/* ------------------------------------------------------------------ */

/* " (<what>: <word>)", the word escaped as every other string of a reply. */
static void print_word(FILE *f, const char *what, const char *word)
{
	fprintf(f, " (%s: ", what);
	ntfsmac_cli_print_safe(f, word);
	fputc(')', f);
}

int ntfsmac_cli_render(const ntfsmac_cli_ctx *ctx, ntfsmac_ctl_cmd cmd, const char *reply)
{
	return ntfsmac_cli_render_skip(ctx, cmd, reply, NULL);
}

int ntfsmac_cli_render_skip(const ntfsmac_cli_ctx *ctx, ntfsmac_ctl_cmd cmd, const char *reply, const char *skip)
{
	json_doc *doc = json_parse(reply, strlen(reply));
	const json_node *root = json_root(doc);
	const json_node *ok = json_member(root, "ok");
	int rc;

	if (root == NULL || root->type != JSON_OBJECT || ok == NULL || ok->type != JSON_BOOL) {
		fputs("ntfsmac: the daemon sent a reply that is not valid.\n", ctx->err);
		json_free(doc);
		return NTFSMAC_CLI_EXIT_UNAVAILABLE;
	}

	if (!ok->boolean) {
		const char *err = json_member_str(root, "error");
		const char *reason = json_member_str(root, "reason");
		const char *status = json_member_str(root, "status");
		const char *text = ntfsmac_cli_error_text(err);
		const char *stext = ntfsmac_cli_status_text(cmd, status);
		const char *rtext = NULL, *ctext = NULL;
		const json_node *vol;
		char tbuf[NTFSMAC_CLI_TEXT_MAX];
		bool generic = false, reason_text = false;

		if (reason != NULL) /* what this command says for the reason, NULL if nothing */
			ctext = cmd == NTFSMAC_CTL_CMD_MOUNT
					? ntfsmac_cli_mount_failed_text(reason, tbuf, sizeof tbuf)
					: ntfsmac_cli_gate_text_cmd(cmd, reason);

		if (err != NULL && strcmp(err, ntfsmac_ctl_error_name(NTFSMAC_CTL_ERR_DENIED)) == 0 && reason != NULL &&
		    ntfsmac_cli_refusal_text(reason) != NULL)
			text = ntfsmac_cli_refusal_text(reason);
		else if (ctext != NULL) {
			text = ctext;
			reason_text = true;
		} else if (stext != NULL)
			text = stext;
		else
			generic = true;
		/*
		 * a reason from an operation (a probe reason code) gets its text on a second line, and so
		 * does a volume reason in the reply of another command than `mount`; not when the first line
		 * already tells the reason (T-M7-60: unmount_running has a text for each command)
		 */
		if (!reason_text) {
			rtext = ntfsmac_cli_reason_text(reason);
			if (rtext == NULL)
				rtext = ntfsmac_cli_vreason_text(reason, tbuf, sizeof tbuf);
		}
		fputs("ntfsmac: ", ctx->err);
		if (text != NULL) {
			fputs(text, ctx->err);
		} else {
			fputs("the request failed (", ctx->err);
			ntfsmac_cli_print_safe(ctx->err, err != NULL ? err : "no error code");
			fputc(')', ctx->err);
		}
		/*
		 * T-M7-38: after the generic text, a word that no table knows is shown as it came; a
		 * failed `mount` names its reason token after the reason's text too (T-M7-37, for support)
		 */
		if ((generic && reason != NULL && rtext == NULL) ||
		    (cmd == NTFSMAC_CTL_CMD_MOUNT && reason_text))
			print_word(ctx->err, "reason", reason);
		if (generic && status != NULL &&
		    !(err != NULL && strcmp(err, ntfsmac_ctl_error_name(NTFSMAC_CTL_ERR_NOT_IMPLEMENTED)) == 0)) /* the text says it */
			print_word(ctx->err, "status", status);
		fputc('\n', ctx->err);
		if (rtext != NULL)
			fprintf(ctx->err, "  %s: %s\n", reason, rtext);
		if (stext != NULL && text == stext) { /* a busy unmount: who holds it, and what to do */
			long pid = pid_of(root);

			if (pid > 0)
				fprintf(ctx->err, "  Process %ld has a file open on it.\n", pid);
			fputs("  Close the programs that use it and try again, or run `ntfsmac unmount --force` "
			      "to unmount it anyway (programs that use the volume may crash).\n",
			      ctx->err);
		}
		/*
		 * T-M7-37: a failed `mount` carries the volume; it is shown as for a mount that worked,
		 * without its `reason` when that is the reason above (said once)
		 */
		vol = json_member(root, "volume");
		if (vol != NULL && vol->type == JSON_OBJECT) {
			const char *vr = json_member_str(vol, "reason");

			fputs("volume:\n", ctx->err);
			dump_skip(ctx->err, vol, 1,
				  reason != NULL && vr != NULL && strcmp(vr, reason) == 0 ? "reason" : NULL);
		}
		rc = NTFSMAC_CLI_EXIT_FAILED;
		if (err != NULL && strcmp(err, ntfsmac_ctl_error_name(NTFSMAC_CTL_ERR_NOT_IMPLEMENTED)) == 0)
			rc = NTFSMAC_CLI_EXIT_UNAVAILABLE;
	} else {
		if (cmd == NTFSMAC_CTL_CMD_LIST)
			render_list(ctx->out, root);
		else if (cmd == NTFSMAC_CTL_CMD_DOCTOR && render_doctor(ctx->out, root, ctx->setup))
			; /* printed */
		else
			dump_skip(ctx->out, root, 0, skip);
		if (cmd == NTFSMAC_CTL_CMD_STATUS && number_of(root, "restart_left_mounted") > 0)
			fprintf(ctx->out,
				"warning: %ld read/write volume(s) were left mounted since the last daemon "
				"start, because the daemon cannot prove they are its own; `ntfsmac doctor` says "
				"more.\n",
				number_of(root, "restart_left_mounted"));
		if (cmd == NTFSMAC_CTL_CMD_STATUS) {
			/* T-M7-43: the restart could not check every volume left open by this Mac */
			const json_node *inc = json_member(root, "restart_reconcile_incomplete");

			if (inc != NULL && inc->type == JSON_BOOL && inc->boolean)
				fputs("warning: the last daemon start could not check every volume left open by "
				      "this Mac, so a read/write volume may be mounted without a warning; `ntfsmac "
				      "doctor` says more.\n",
				      ctx->out);
		}
		rc = NTFSMAC_CLI_EXIT_OK;
	}
	json_free(doc);
	return rc;
}

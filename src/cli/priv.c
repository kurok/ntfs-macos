/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The flow shared by `ntfsmac journal-clear`, `ntfsmac repair --clear-dirty` and `ntfsmac repair
 * --sync-mirror` (T-M4-14, T-M4-16,
 * docs/ARCHITECTURE.md section 3.4, ADR-017, ADR-019):
 *
 *   1. say what the action does and does not do;
 *   2. collect the typed label and serial (a guard against mistakes, not a boundary);
 *   3. get the administrator authorization. In the product (root fallback of ADR-019, chosen
 *      after U17) the caller must be root (sudo): there is no dialog and no form, and a caller
 *      that is not root is told to run the command with sudo before anything is typed. In a
 *      build without the fallback: a system password dialog, with a time limit of our own
 *      because the call does not fail without a GUI session (U17);
 *   4. send the request on the XPC service, never on the socket, and free the authorization;
 *   5. show the reply.
 *
 * The authorization form goes only to NTFSMAC_CTL_XPC_SERVICE: there is no option to name
 * another service or socket.
 */
#include <ctype.h>
#include <string.h>
#include <unistd.h>

#include "cli.h"
#include "json.h"
#include "ntfsmac/probe.h"

#define PRIV_LABEL_MAX 255u /* the daemon's limit for confirm_label (decoded bytes) */

int ntfsmac_cli_root_only(void)
{
#if defined(NTFSMAC_CTL_AUTHZ_FALLBACK_ROOT) && NTFSMAC_CTL_AUTHZ_FALLBACK_ROOT
	return 1;
#else
	return 0;
#endif
}

bool ntfsmac_cli_ctx_root_only(const ntfsmac_cli_ctx *ctx)
{
	const ntfsmac_cli_priv_hooks *h = ctx->hooks;

	return h != NULL && h->root_only != NULL ? h->root_only() != 0 : ntfsmac_cli_root_only() != 0;
}

/*
 * The re-check of a busy device 5 s, two probes of 20 s (sync-mirror probes again after the write),
 * volmark up to 20 s + 120 s: 185 s, and the daemon's own work.
 */
#define PRIV_EXCHANGE_TIMEOUT_MS 200000

static void usage_priv(const ntfsmac_cli_ctx *ctx, const char *name, const char *flag)
{
	fprintf(ctx->err, "usage: ntfsmac %s%s%s [--label TEXT --serial HEX8] <bsd>\n", name,
		flag != NULL ? " " : "", flag != NULL ? flag : "");
}

/* Read one line from `in`, without its line end. false at end of file or on an empty line. */
static bool read_line(FILE *in, char *buf, size_t cap)
{
	size_t n;

	if (fgets(buf, (int)cap, in) == NULL)
		return false;
	n = strlen(buf);
	while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r'))
		buf[--n] = '\0';
	return n > 0 && n < cap - 1;
}

static bool serial_shape(char *s)
{
	size_t i;

	if (strlen(s) != 8u)
		return false;
	for (i = 0; s[i] != '\0'; i++) {
		if (!isxdigit((unsigned char)s[i]))
			return false;
		s[i] = (char)toupper((unsigned char)s[i]); /* the daemon wants upper case */
	}
	return true;
}

/* What the daemon found worth a stronger word (section 3.5, path 3 and ADR-017): `warning` of `obj`. */
static void print_warning(const ntfsmac_cli_ctx *ctx, const json_node *obj)
{
	const char *text = ntfsmac_cli_warning_text(json_member_str(obj, "warning"));

	if (text != NULL)
		fprintf(ctx->err, "%s\n", text);
}

/* A refused or failed `repair --sync-mirror` that still carries the state of the fresh check. */
static void print_mirror_state(const ntfsmac_cli_ctx *ctx, const json_node *reply)
{
	const char *state = json_member_str(reply, "state");

	if (state != NULL) {
		fputs("A fresh check of the volume shows: ", ctx->err);
		ntfsmac_cli_print_safe(ctx->err, state);
		fputs(".\n", ctx->err);
	}
}

/* After `repair --sync-mirror`: what the fresh probe says now, and what is still up to the user. */
static void print_mirror_result(const ntfsmac_cli_ctx *ctx, const json_node *reply)
{
	const char *state = json_member_str(reply, "state");

	fputs("The mirror was repaired. A fresh check of the volume now shows: ", ctx->err);
	ntfsmac_cli_print_safe(ctx->err, state != NULL ? state : "unknown");
	fputs(".\nThis was not a check of the file system. The volume was not mounted; the next "
	      "mount decides again, and a volume that still has the dirty flag set is read-only. "
	      "Windows chkdsk is the way to check it.\n",
	      ctx->err);
}

/*
 * ADR-017: the specific warnings come BEFORE the typed confirmation and the password. The facts are
 * in the read-only `status` reply. If the daemon cannot say (NULL), only the general text has been
 * shown; the daemon re-checks everything and repeats the warnings in its reply either way. The
 * caller frees the document.
 */
static json_doc *ask_status(const ntfsmac_cli_ctx *ctx, const ntfsmac_cli_priv_hooks *h, const char *bsd)
{
	int (*xchg)(const char *, const char *, int, char *, size_t, char *, size_t) =
		h != NULL && h->sock_exchange != NULL ? h->sock_exchange : ntfsmac_cli_exchange;
	ntfsmac_cli_req req;
	char reply[NTFSMAC_CTL_REPLY_MAX], why[256];

	ntfsmac_cli_req_begin(&req, NTFSMAC_CTL_CMD_STATUS);
	ntfsmac_cli_req_str(&req, "bsd", bsd);
	if (ntfsmac_cli_req_end(&req) != 0 ||
	    xchg(ctx->socket_path, req.buf, NTFSMAC_CLI_SOCKET_TIMEOUT_MS, reply, sizeof reply, why,
		 sizeof why) != 0)
		return NULL;
	return json_parse(reply, strlen(reply));
}

/*
 * Both repairs accept a volume whose name walk ran out of time (T-M7-81, ADR-023), so the user must
 * know before the confirmation that a part of the volume was not looked at. The last verdict the
 * daemon has says so. The check that the daemon runs for the request itself can still end in
 * another way than the last one: the general text covers that, and print_scan_result() after it.
 */
static void print_scan_facts(const ntfsmac_cli_ctx *ctx, const json_node *status)
{
	const json_node *codes = json_member(json_member(status, "probe"), "reason_codes");
	const json_node *c = codes != NULL && codes->type == JSON_ARRAY ? codes->first : NULL;
	static const char *const code[] = {
#define X(id, str) [NTFSMAC_PROBE_REASON_##id] = str,
		NTFSMAC_PROBE_REASON_LIST(X)
#undef X
	};

	while (c != NULL &&
	       !(c->type == JSON_STRING && strcmp(c->text, code[NTFSMAC_PROBE_REASON_NAMES_TIMED_OUT]) == 0))
		c = c->next;
	if (c != NULL)
		fputs("Warning: the last check of the file names on this volume did not finish in its "
		      "time. No check that was made failed. Directories that were not listed yet were "
		      "checked in their record only; damage in the rest cannot be ruled out. Windows "
		      "chkdsk is strongly preferred.\n",
		      ctx->err);
}

/* The same for the check that the daemon ran for this request. */
static void print_scan_result(const ntfsmac_cli_ctx *ctx, const json_node *reply)
{
	const char *check = json_member_str(reply, "name_check");

	if (check != NULL && strcmp(check, NTFSMAC_CTL_NAME_CHECK_TIMED_OUT) == 0)
		fputs("Warning: the check of the file names did not finish in its time. Directories that "
		      "were not listed yet were checked in their record only; damage in the rest cannot "
		      "be ruled out. Run Windows chkdsk before you rely on this volume. While this check does not finish, this Mac "
		      "mounts the volume read-only.\n",
		      ctx->err);
}

/*
 * What is special about the journal entry (ADR-017): the `journal` member of the `status` reply
 * (the entry's state, the lost-flush pattern, the time this Mac left the volume open). An entry that
 * the daemon could not read has no time, only the warning that says so (T-M7-103); true for such an
 * entry.
 */
static bool print_entry_facts(const ntfsmac_cli_ctx *ctx, const json_node *status)
{
	const json_node *jn = json_member(status, "journal");
	const char *when, *state;

	if (jn == NULL || jn->type != JSON_OBJECT)
		return false;
	when = json_member_str(jn, "left_open");
	if (when != NULL) {
		fputs("This Mac left the volume open on ", ctx->err);
		ntfsmac_cli_print_safe(ctx->err, when);
		fputs(" (UTC); files written in that session may be incomplete or damaged. Windows "
		      "chkdsk is strongly preferred.\n",
		      ctx->err);
	}
	print_warning(ctx, jn);
	state = json_member_str(jn, "state");
	return state != NULL && strcmp(state, NTFSMAC_CTL_JOURNAL_STATE_UNREADABLE) == 0;
}

/*
 * The answer to `journal-clear` for an entry that the daemon could not read is `write_error`: a word that
 * every older `ntfsmac` has its strongest text for. But nobody knows how that session ended (T-M7-103).
 */
static bool end_not_known(const json_node *reply, bool unreadable)
{
	const char *word = json_member_str(reply, "warning");

	return unreadable && word != NULL && strcmp(word, NTFSMAC_CTL_WARNING_WRITE_ERROR) == 0;
}

int ntfsmac_cli_priv_run(const ntfsmac_cli_ctx *ctx, ntfsmac_ctl_cmd cmd,
			 ntfsmac_ctl_repair_action action, int argc, char **argv)
{
	const ntfsmac_cli_priv_hooks *h = ctx->hooks;
	const char *name = cmd == NTFSMAC_CTL_CMD_JOURNAL_CLEAR ? "journal-clear" : "repair";
	const bool mirror = action == NTFSMAC_CTL_REPAIR_SYNC_MIRROR;
	const char *flag = action == NTFSMAC_CTL_REPAIR_NONE ? NULL
			   : mirror			     ? "--sync-mirror"
							     : "--clear-dirty";
	const char *label_arg = NULL, *serial_arg = NULL, *bsd = NULL;
	char label[PRIV_LABEL_MAX + 2];
	char serial[16];
	char hex[2 * NTFSMAC_CTL_AUTH_FORM_BYTES + 1];
	char why[160];
	char reply[NTFSMAC_CTL_REPLY_MAX];
	ntfsmac_cli_req req;
	ntfsmac_cli_authz *az = NULL;
	FILE *in = (h != NULL && h->in != NULL) ? h->in : stdin;
	bool root = h != NULL && h->is_root != NULL ? h->is_root() != 0 : geteuid() == 0;
	bool root_only = ntfsmac_cli_ctx_root_only(ctx);
	bool unreadable = false; /* the entry, as `status` said before the confirmation */
	int rc, i;

	for (i = 0; i < argc; i++) {
		if (strcmp(argv[i], "--label") == 0 && i + 1 < argc && label_arg == NULL)
			label_arg = argv[++i];
		else if (strcmp(argv[i], "--serial") == 0 && i + 1 < argc && serial_arg == NULL)
			serial_arg = argv[++i];
		else if (argv[i][0] != '-' && bsd == NULL)
			bsd = argv[i];
		else {
			usage_priv(ctx, name, flag);
			return NTFSMAC_CLI_EXIT_USAGE;
		}
	}
	if (!ntfsmac_ctl_bsd_valid(bsd)) {
		fputs("ntfsmac: a BSD name is needed, for example disk4s1.\n", ctx->err);
		usage_priv(ctx, name, flag);
		return NTFSMAC_CLI_EXIT_USAGE;
	}

	/* The daemon would refuse a caller that is not root: say so before anything is typed. */
	if (root_only && !root) {
		fprintf(ctx->err,
			"ntfsmac: %s needs administrator rights. Run it again with sudo: "
			"sudo ntfsmac %s%s%s %s\n",
			name, name, flag != NULL ? " " : "", flag != NULL ? flag : "", bsd);
		return NTFSMAC_CLI_EXIT_FAILED;
	}

	/* 1. What it does and what it does not do (ADR-017). */
	if (cmd == NTFSMAC_CTL_CMD_JOURNAL_CLEAR)
		fputs("This removes the record that this Mac left the volume open, so that the next mount "
		      "can be read/write again. It does not check or repair the file system. If the "
		      "earlier session ended unclean, files written in it may be incomplete or damaged; "
		      "Windows chkdsk is strongly preferred. The volume's current mount is not changed.\n",
		      ctx->err);
	else if (mirror)
		fputs("This copies the first records of the $MFT over their copies in the $MFTMirr, the mirror "
		      "that NTFS-3G refuses to mount when an update to the two was interrupted. It writes only "
		      "the records that differ, never the data region, never the log, and it does not touch "
		      "the dirty flag or this Mac's session journal. It does not check or repair the file "
		      "system: Windows chkdsk is still the check. It is refused unless the volume shows "
		      "exactly this damage, and the volume must not be mounted. It is not mounted for you "
		      "afterwards: the next mount decides again.\n",
		      ctx->err);
	else
		fputs("This clears the dirty flag on the volume. It does not check or repair the file "
		      "system. If this Mac left the volume open earlier, files written in that session may "
		      "be incomplete or damaged; Windows chkdsk is strongly preferred. The volume must not "
		      "be mounted.\n",
		      ctx->err);

	if (cmd == NTFSMAC_CTL_CMD_REPAIR)
		fputs("The volume is checked again before the write. If the check of the file names does "
		      "not finish in its time, the repair is still made when no check that was made failed, "
		      "now or earlier since the disk was attached. Directories that were not listed yet "
		      "were checked in their record only; damage in the rest cannot be ruled out.\n",
		      ctx->err);
	{
		json_doc *status = ask_status(ctx, h, bsd);

		if (!mirror) /* --sync-mirror does not touch the journal */
			unreadable = print_entry_facts(ctx, json_root(status));
		if (cmd == NTFSMAC_CTL_CMD_REPAIR)
			print_scan_facts(ctx, json_root(status));
		json_free(status);
	}

	/* 2. The typed confirmation. */
	if (label_arg != NULL) {
		if (strlen(label_arg) > PRIV_LABEL_MAX) {
			fputs("ntfsmac: the label is too long.\n", ctx->err);
			return NTFSMAC_CLI_EXIT_USAGE;
		}
		snprintf(label, sizeof label, "%s", label_arg);
	} else {
		fputs("Type the volume label exactly as `ntfsmac list` shows it: ", ctx->err);
		fflush(ctx->err);
		if (!read_line(in, label, sizeof label) || strlen(label) > PRIV_LABEL_MAX) {
			fputs("\nntfsmac: no label was typed; nothing was done.\n", ctx->err);
			return NTFSMAC_CLI_EXIT_USAGE;
		}
	}
	if (serial_arg != NULL) {
		snprintf(serial, sizeof serial, "%s", serial_arg);
	} else {
		fputs("Type the last 8 hex digits of the volume serial: ", ctx->err);
		fflush(ctx->err);
		if (!read_line(in, serial, sizeof serial)) {
			fputs("\nntfsmac: no serial was typed; nothing was done.\n", ctx->err);
			return NTFSMAC_CLI_EXIT_USAGE;
		}
	}
	if (!serial_shape(serial)) {
		fputs("ntfsmac: the serial is the last 8 hex digits, for example 1A2B3C4D.\n", ctx->err);
		return NTFSMAC_CLI_EXIT_USAGE;
	}

	/* 3. Administrator authorization. */
	hex[0] = '\0';
	if (root) {
		if (!root_only)
			fputs("ntfsmac: running as root, so there is no password dialog. This daemon "
			      "expects the dialog and may refuse the request.\n",
			      ctx->err);
	} else {
		int (*acquire)(const char *, char *, ntfsmac_cli_authz **, char *, size_t) =
			h != NULL && h->authz_acquire != NULL ? h->authz_acquire
							      : ntfsmac_cli_authz_acquire;

		fprintf(ctx->err,
			"ntfsmac: a system dialog will ask for an administrator password (waiting up to %d "
			"seconds). If none appears, run this command from a terminal in the logged-in "
			"desktop session.\n",
			NTFSMAC_CLI_PROMPT_TIMEOUT_S);
		fflush(ctx->err);
		if (acquire(cmd == NTFSMAC_CTL_CMD_JOURNAL_CLEAR
				    ? "ntfsmac wants to clear the session journal entry of a volume."
			    : mirror ? "ntfsmac wants to repair the MFT mirror of a volume."
				     : "ntfsmac wants to clear the dirty flag of a volume.",
			    hex, &az, why, sizeof why) != 0) {
			fprintf(ctx->err, "ntfsmac: %s.\n", why);
			return NTFSMAC_CLI_EXIT_FAILED;
		}
	}

	/* 4. The request, on the XPC service only. */
	ntfsmac_cli_req_begin(&req, cmd);
	ntfsmac_cli_req_str(&req, "bsd", bsd);
	if (action != NTFSMAC_CTL_REPAIR_NONE)
		ntfsmac_cli_req_str(&req, "action", ntfsmac_ctl_repair_action_name(action));
	ntfsmac_cli_req_str(&req, "confirm_label", label);
	ntfsmac_cli_req_str(&req, "confirm_serial", serial);
	if (!root)
		ntfsmac_cli_req_str(&req, "auth", hex);
	if (ntfsmac_cli_req_end(&req) != 0) {
		fputs("ntfsmac: the request is too long.\n", ctx->err);
		rc = NTFSMAC_CLI_EXIT_USAGE;
		goto done;
	}
	{
		int (*xchg)(const char *, const char *, int, char *, size_t, char *, size_t) =
			h != NULL && h->exchange != NULL ? h->exchange
							 : ntfsmac_cli_privileged_exchange;

		if (xchg(NTFSMAC_CTL_XPC_SERVICE, req.buf, PRIV_EXCHANGE_TIMEOUT_MS, reply,
			 sizeof reply, why, sizeof why) != 0) {
			fprintf(ctx->err, "ntfsmac: %s.\n", why);
			rc = NTFSMAC_CLI_EXIT_UNAVAILABLE;
			goto done;
		}
	}
	/* 5. Show it. */
	{
		json_doc *doc = json_parse(reply, strlen(reply));
		const json_node *obj = json_root(doc);
		const bool not_known = end_not_known(obj, unreadable);

		rc = ntfsmac_cli_render_skip(ctx, cmd, reply, not_known ? "warning" : NULL);
		if (rc == NTFSMAC_CLI_EXIT_OK && mirror) {
			print_mirror_result(ctx, obj);
		} else if (rc == NTFSMAC_CLI_EXIT_OK && not_known) {
			/* the word and the text of before the confirmation, in place of those of the reply */
			fputs("warning: " NTFSMAC_CTL_WARNING_UNREADABLE "\n", ctx->out);
			fprintf(ctx->err, "%s\n", ntfsmac_cli_warning_text(NTFSMAC_CTL_WARNING_UNREADABLE));
		} else if (rc == NTFSMAC_CLI_EXIT_OK) {
			print_warning(ctx, obj);
		} else if (mirror) {
			print_mirror_state(ctx, obj);
		}
		if (rc == NTFSMAC_CLI_EXIT_OK && cmd == NTFSMAC_CTL_CMD_REPAIR)
			print_scan_result(ctx, obj);
		json_free(doc);
	}
done:
	memset(hex, 0, sizeof hex);
	memset(req.buf, 0, sizeof req.buf); /* the request holds the form */
	if (az != NULL) {
		void (*release)(ntfsmac_cli_authz *) =
			h != NULL && h->authz_release != NULL ? h->authz_release
							      : ntfsmac_cli_authz_release;

		release(az);
	}
	return rc;
}

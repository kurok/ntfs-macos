/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-CTL-CLI-01..05: the `ntfsmac` CLI library. U-CTL-CLI-08 (T-M7-60): `unmount_running`.
 * U-CTL-CLI-09 (T-M7-77): every volume reason has a sentence in a failed `mount` and in `status`.
 * U-CTL-CLI-11 (T-M7-141): docs/REASONS.md has every reason word of the code, and no other.
 * U-CTL-CLI-12 (T-M7-104): the help text fits the build, and one time limit for the socket.
 * U-CTL-CLI-13 (T-M7-106): a wrong disk name is a usage error of every command, and nothing is sent.
 * U-CTL-CLI-16 (T-M7-168): `doctor` prints the same with and without the names of the findings.
 * U-CTL-CLI-15 (T-M7-167): `--version` is answered by the command itself.
 * U-CTL-CLI-17 (T-M7-181): a daemon that closes before it has the whole request.
 *   01 reason, refusal and error text tables cover every code
 *   02 request builder: escaping and the size limit
 *   03 safe printing of strings that are not trustworthy
 *   04 rendering of replies (list table, dump, refusals, exit codes)
 *   07 who answers (T-M7-36): with an expected server uid that is not the
 *      server's, nothing is sent and the exchange fails
 *   05 the CLI against the real control server (fake operations): arguments,
 *      requests on the wire, exit codes, daemon not running, daemon busy (a
 *      socket whose accept queue is full: retried, then "busy or not running")
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "check.h"
#include "cli.h"
#include "fakes.h"
#include "json.h"
#include "ntfsmac/probe.h"
#include "internal.h"
#include "report.h"

/* T-M7-177: when a disk must stay connected, in each text of `unmount_running` that says so */
#define UNPLUG_WHILE                                                                     \
	"while `ntfsmac list` shows any volume on it as Unmounting or with a mount point, " \
	"or while another volume on it is mounted"

/* the doctor codes and the oldest macFUSE of the CLI are those of the daemon (M6) */
_Static_assert((int)NTFSMAC_CLI_DOCTOR_MACFUSE_INSTALLED == (int)NTFSMAC_DOCTOR_MACFUSE_INSTALLED, "doctor code");
_Static_assert((int)NTFSMAC_CLI_DOCTOR_MACFUSE_VERSION == (int)NTFSMAC_DOCTOR_MACFUSE_VERSION, "doctor code");
_Static_assert((int)NTFSMAC_CLI_DOCTOR_MACFUSE_EXTENSION == (int)NTFSMAC_DOCTOR_MACFUSE_EXTENSION, "doctor code");
_Static_assert((int)NTFSMAC_CLI_DOCTOR_CONFLICT_NONE == (int)NTFSMAC_DOCTOR_CONFLICT_NONE, "doctor code");
_Static_assert((int)NTFSMAC_CLI_DOCTOR_CONFLICT_PARAGON == (int)NTFSMAC_DOCTOR_CONFLICT_PARAGON, "doctor code");
_Static_assert((int)NTFSMAC_CLI_DOCTOR_CONFLICT_TUXERA == (int)NTFSMAC_DOCTOR_CONFLICT_TUXERA, "doctor code");
_Static_assert((int)NTFSMAC_CLI_DOCTOR_CONFLICT_OTHER == (int)NTFSMAC_DOCTOR_CONFLICT_OTHER, "doctor code");
_Static_assert((int)NTFSMAC_CLI_DOCTOR_CONFLICT_UNREADABLE == (int)NTFSMAC_DOCTOR_CONFLICT_UNREADABLE, "doctor code");
_Static_assert((int)NTFSMAC_CLI_DOCTOR_JOURNAL_ENTRIES == (int)NTFSMAC_DOCTOR_JOURNAL_ENTRIES, "doctor code");
_Static_assert((int)NTFSMAC_CLI_DOCTOR_JOURNAL_CORRUPT == (int)NTFSMAC_DOCTOR_JOURNAL_CORRUPT, "doctor code");
_Static_assert((int)NTFSMAC_CLI_DOCTOR_JOURNAL_CLEARED == (int)NTFSMAC_DOCTOR_JOURNAL_CLEARED, "doctor code");
_Static_assert((int)NTFSMAC_CLI_DOCTOR_JOURNAL_UNREADABLE == (int)NTFSMAC_DOCTOR_JOURNAL_UNREADABLE, "doctor code");
_Static_assert((int)NTFSMAC_CLI_DOCTOR_NOTIFY_DELIVERY == (int)NTFSMAC_DOCTOR_NOTIFY_DELIVERY, "doctor code");
_Static_assert((int)NTFSMAC_CLI_DOCTOR_JOURNAL_LARGE == (int)NTFSMAC_DOCTOR_JOURNAL_LARGE, "doctor code");
_Static_assert((int)NTFSMAC_CLI_DOCTOR_RECONCILE_LEFT_MOUNTED == (int)NTFSMAC_DOCTOR_RECONCILE_LEFT_MOUNTED,
	       "doctor code");
_Static_assert(NTFSMAC_CLI_BANNER_WAIT_S * 1000 == (int)NTFSMAC_BANNER_WAIT_MS, "banner wait");
_Static_assert(NTFSMAC_CLI_BANNER_APP_OFF == NTFSMAC_BANNER_APP_OFF, "banner off");
_Static_assert(NTFSMAC_CLI_BANNER_APP_NO_ANSWER == NTFSMAC_BANNER_APP_NO_ANSWER, "banner no answer");
_Static_assert((int)NTFSMAC_CLI_DOCTOR_LIBFUSE_ROOT_ONLY == (int)NTFSMAC_DOCTOR_LIBFUSE_ROOT_ONLY, "doctor code");
_Static_assert((int)NTFSMAC_CLI_DOCTOR_RECONCILE_INCOMPLETE == (int)NTFSMAC_DOCTOR_RECONCILE_INCOMPLETE,
	       "doctor code");
_Static_assert(8 == (int)NTFSMAC_LIB_NOT_FILE && 4 == (int)NTFSMAC_LIB_NOT_DIR, "the CLI text of a missing libfuse");
_Static_assert(1 == (int)NTFSMAC_LIB_BAD_PATH && 2 == (int)NTFSMAC_LIB_UNREADABLE && 3 == (int)NTFSMAC_LIB_DIR_LINK &&
		       6 == (int)NTFSMAC_LIB_LINK_RELATIVE && 7 == (int)NTFSMAC_LIB_LINK_TO_LINK,
	       "the CLI text of a libfuse link");
_Static_assert(5 == (int)NTFSMAC_LIB_DIR_WRITABLE && 9 == (int)NTFSMAC_LIB_FILE_WRITABLE,
	       "the CLI text of a libfuse owner or mode");
_Static_assert((int)NTFSMAC_CLI_DOCTOR_EXT_NOT_APPROVED == (int)NTFSMAC_EXT_NOT_APPROVED, "ext state");
_Static_assert((int)NTFSMAC_CLI_DOCTOR_EXT_NOT_FOUND == (int)NTFSMAC_EXT_NOT_FOUND, "ext state");
_Static_assert((int)NTFSMAC_CLI_DOCTOR_DISK_ACCESS == (int)NTFSMAC_DOCTOR_DISK_ACCESS, "doctor code");
_Static_assert((int)NTFSMAC_CLI_DOCTOR_ACCESS_REFUSED == (int)NTFSMAC_ACCESS_REFUSED, "disk access");
_Static_assert((int)NTFSMAC_CLI_DOCTOR_ACCESS_UNKNOWN == (int)NTFSMAC_ACCESS_UNKNOWN, "disk access");
_Static_assert(NTFSMAC_CLI_MACFUSE_MIN_MAJOR == NTFSMAC_MACFUSE_MIN_MAJOR, "macFUSE minimum");
_Static_assert(NTFSMAC_CLI_MACFUSE_MIN_MINOR == NTFSMAC_MACFUSE_MIN_MINOR, "macFUSE minimum");
/* U-CTL-CLI-12: the CLI does not give up on a daemon that is alive and only busy */
_Static_assert(NTFSMAC_CLI_SOCKET_TIMEOUT_MS > NTFSMAC_CLI_CONNECT_RETRY_MS + (int)NTFSMAC_CTL_CONN_HOLD_MAX_MS,
	       "the time limit of the socket");

/* ---------------- 01 ---------------- */

static void test_tables(void)
{
	static const char *const reasons[] = {
#define X(id, str) str,
		NTFSMAC_PROBE_REASON_LIST(X)
#undef X
	};
	unsigned i;

	for (i = 0; i < sizeof reasons / sizeof reasons[0]; i++) {
		const char *t = ntfsmac_cli_reason_text(reasons[i]);

		if (t == NULL)
			fprintf(stderr, "no text for reason %s\n", reasons[i]);
		CHECK(t != NULL && t[0] != '\0');
	}
	CHECK_EQ_INT(sizeof reasons / sizeof reasons[0], NTFSMAC_PROBE_REASON_COUNT_);
	CHECK(ntfsmac_cli_reason_text("NO_SUCH_CODE") == NULL);
	CHECK(ntfsmac_cli_reason_text("") == NULL);
	CHECK(ntfsmac_cli_reason_text(NULL) == NULL);
	CHECK(ntfsmac_cli_reason_text("flag_dirty") == NULL); /* codes are exact */
	/* T-M7-24: a valid NFC name with a character the probe's tables do not know counts too */
	CHECK(strcmp(ntfsmac_cli_reason_text("NAMES_NOT_NFC"),
		     "Some file names are not in Unicode NFC form, or hold characters this version "
		     "does not know.") == 0);

	for (i = 0; i < NTFSMAC_CTL_REFUSE_COUNT_; i++) {
		const char *t = ntfsmac_cli_refusal_text(ntfsmac_ctl_refusal_name((ntfsmac_ctl_refusal)i));

		CHECK(t != NULL && t[0] != '\0');
	}
	CHECK(ntfsmac_cli_refusal_text("x") == NULL);
	for (i = 0; i < NTFSMAC_CTL_ERR_COUNT_; i++) {
		const char *t = ntfsmac_cli_error_text(ntfsmac_ctl_error_name((ntfsmac_ctl_error)i));

		CHECK(t != NULL && t[0] != '\0');
	}
	CHECK(ntfsmac_cli_error_text(NULL) == NULL);

	/*
	 * T-M7-38: every word that an operation of the daemon writes into a failed reply has a text
	 * for every command it can come from (a reason: the command's gate text, or the text of a
	 * volume reason, which the renderer prints under the generic line; a status: its own text)
	 */
	{
		static const struct {
			bool is_status;
			const char *word;
			ntfsmac_ctl_cmd cmd;
		} words[] = {
#define IS_STATUS_REASON false
#define IS_STATUS_STATUS true
#define X(member, word, cmd) {IS_STATUS_##member, word, NTFSMAC_CTL_CMD_##cmd},
			NTFSMAC_CTL_OP_WORD_LIST(X)
#undef X
#undef IS_STATUS_REASON
#undef IS_STATUS_STATUS
		};
		char buf[NTFSMAC_CLI_TEXT_MAX];
		size_t k;

		CHECK(sizeof words / sizeof words[0] >= 10);
		for (k = 0; k < sizeof words / sizeof words[0]; k++) {
			const char *t = words[k].is_status
						? ntfsmac_cli_status_text(words[k].cmd, words[k].word)
						: ntfsmac_cli_gate_text_cmd(words[k].cmd, words[k].word);

			/*
			 * not for the privileged commands: `probe_failed`, `binding` and `journal` of a
			 * volume have a text too, but it is about something else (T-M7-105)
			 */
			if (t == NULL && !words[k].is_status && words[k].cmd != NTFSMAC_CTL_CMD_JOURNAL_CLEAR &&
			    words[k].cmd != NTFSMAC_CTL_CMD_REPAIR)
				t = ntfsmac_cli_vreason_text(words[k].word, buf, sizeof buf);
			if (t == NULL)
				fprintf(stderr, "no text for %s of %s\n", words[k].word,
					ntfsmac_ctl_cmd_name(words[k].cmd));
			CHECK(t != NULL && t[0] != '\0');
		}
		/* wrong_state: one text per command, and none for a command that cannot get it */
		{
			const char *m = ntfsmac_cli_gate_text_cmd(NTFSMAC_CTL_CMD_MOUNT, "wrong_state");
			const char *u = ntfsmac_cli_gate_text_cmd(NTFSMAC_CTL_CMD_UNMOUNT, "wrong_state");

			CHECK(m != NULL && strstr(m, "already mounted") != NULL);
			CHECK(u != NULL && strstr(u, "not mounted by ntfsmac") != NULL);
		}
		CHECK(ntfsmac_cli_gate_text_cmd(NTFSMAC_CTL_CMD_LIST, "wrong_state") == NULL);
		CHECK(ntfsmac_cli_status_text(NTFSMAC_CTL_CMD_MOUNT, "busy") == NULL);
		CHECK(ntfsmac_cli_status_text(NTFSMAC_CTL_CMD_UNMOUNT, NULL) == NULL);
		CHECK(ntfsmac_cli_gate_text_cmd(NTFSMAC_CTL_CMD_MOUNT, NULL) == NULL);
	}

	/* T-M7-105: every gate word has a text, and every warning has one of its own */
	{
		static const char *const gates[] = {
#define X(id, word) word,
			NTFSMAC_CTL_GATE_LIST(X)
#undef X
		};
		static const char *const warnings[] = {
#define X(word) word,
			NTFSMAC_CTL_WARNING_LIST(X)
#undef X
		};
		size_t k, m;

		for (k = 0; k < sizeof gates / sizeof gates[0]; k++) {
			const char *t = ntfsmac_cli_gate_text(gates[k]);

			if (t == NULL)
				fprintf(stderr, "no text for the gate %s\n", gates[k]);
			CHECK(t != NULL && t[0] != '\0');
		}
		for (k = 0; k < sizeof warnings / sizeof warnings[0]; k++) {
			const char *t = ntfsmac_cli_warning_text(warnings[k]);

			if (t == NULL)
				fprintf(stderr, "no text for the warning %s\n", warnings[k]);
			CHECK(t != NULL && strncmp(t, "Warning: ", 9) == 0);
			for (m = 0; t != NULL && m < k; m++) {
				const char *o = ntfsmac_cli_warning_text(warnings[m]);

				CHECK(o == NULL || strcmp(t, o) != 0);
			}
		}
		CHECK(ntfsmac_cli_warning_text(NTFSMAC_CTL_WARNING_NONE) == NULL);
		CHECK(ntfsmac_cli_warning_text("x") == NULL);
		CHECK(ntfsmac_cli_warning_text(NULL) == NULL);
	}
}

/* ---------------- 02 ---------------- */

static void test_req(void)
{
	ntfsmac_cli_req r;
	char big[NTFSMAC_CTL_LINE_MAX + 100];

	ntfsmac_cli_req_begin(&r, NTFSMAC_CTL_CMD_MOUNT);
	ntfsmac_cli_req_str(&r, "bsd", "disk4s1");
	ntfsmac_cli_req_bool(&r, "force", true);
	CHECK_EQ_INT(ntfsmac_cli_req_end(&r), 0);
	CHECK(strcmp(r.buf, "{\"cmd\":\"mount\",\"bsd\":\"disk4s1\",\"force\":true}") == 0);

	ntfsmac_cli_req_begin(&r, NTFSMAC_CTL_CMD_LIST);
	ntfsmac_cli_req_str(&r, "k", "a\"b\\c\n\x01\x1f \xc3\xa9");
	CHECK_EQ_INT(ntfsmac_cli_req_end(&r), 0);
	CHECK(strcmp(r.buf, "{\"cmd\":\"list\",\"k\":\"a\\\"b\\\\c\\u000a\\u0001\\u001f \xc3\xa9\"}") == 0);

	/* too long: refused, never a cut line */
	memset(big, 'a', sizeof big);
	big[sizeof big - 1] = '\0';
	ntfsmac_cli_req_begin(&r, NTFSMAC_CTL_CMD_STATUS);
	ntfsmac_cli_req_str(&r, "bsd", big);
	CHECK_EQ_INT(ntfsmac_cli_req_end(&r), -1);
	CHECK(r.overflow);
	/* the largest value that still fits */
	{
		size_t fixed = strlen("{\"cmd\":\"status\",\"bsd\":\"\"}");
		size_t room = NTFSMAC_CTL_LINE_MAX - 1 - fixed;

		big[room] = '\0';
		ntfsmac_cli_req_begin(&r, NTFSMAC_CTL_CMD_STATUS);
		ntfsmac_cli_req_str(&r, "bsd", big);
		CHECK_EQ_INT(ntfsmac_cli_req_end(&r), 0);
		CHECK(strlen(r.buf) <= NTFSMAC_CTL_LINE_MAX);
	}
}

/* ---------------- 03 ---------------- */

/* Run print_safe into a memory stream. */
static char *safe(const char *s, size_t *cols)
{
	char *out = NULL;
	size_t len = 0;
	FILE *f = open_memstream(&out, &len);

	*cols = ntfsmac_cli_print_safe(f, s);
	fclose(f);
	return out;
}

static void test_safe(void)
{
	size_t cols;
	char *o;

	o = safe("plain text 123", &cols);
	CHECK(strcmp(o, "plain text 123") == 0);
	CHECK_EQ_INT(cols, 14);
	free(o);
	/* valid UTF-8 passes unchanged, one column per code point */
	o = safe("caf\xc3\xa9 \xe2\x82\xac \xf0\x9f\x98\x80", &cols);
	CHECK(strcmp(o, "caf\xc3\xa9 \xe2\x82\xac \xf0\x9f\x98\x80") == 0);
	CHECK_EQ_INT(cols, 8);
	free(o);
	/* control bytes, escape, DEL, NUL-free: shown as \xNN */
	o = safe("a\x1b[31mb\rc\nd\x7f\x07", &cols);
	CHECK(strcmp(o, "a\\x1B[31mb\\x0Dc\\x0Ad\\x7F\\x07") == 0);
	CHECK(strchr(o, '\x1b') == NULL);
	free(o);
	/* C1 controls (U+0080..U+009F) and bidirectional controls */
	o = safe("\xc2\x9b" "31m", &cols);
	CHECK(strcmp(o, "\\xC2\\x9B" "31m") == 0);
	free(o);
	o = safe("x\xe2\x80\xae" "y\xe2\x81\xa6z\xe2\x80\x8e", &cols);
	CHECK(strcmp(o, "x\\xE2\\x80\\xAEy\\xE2\\x81\\xA6z\\xE2\\x80\\x8E") == 0);
	free(o);
	/* invisible and direction-changing code points are escaped, each byte as \xNN */
	{
		static const struct {
			const char *in, *out;
		} cases[] = {
			{"\xd8\x9c", "\\xD8\\x9C"},          /* U+061C */
			{"\xe2\x80\x8b", "\\xE2\\x80\\x8B"}, /* U+200B */
			{"\xe2\x80\x8c", "\\xE2\\x80\\x8C"},
			{"\xe2\x80\x8d", "\\xE2\\x80\\x8D"},
			{"\xe2\x80\x8e", "\\xE2\\x80\\x8E"},
			{"\xe2\x80\x8f", "\\xE2\\x80\\x8F"}, /* U+200F */
			{"\xe2\x80\xa8", "\\xE2\\x80\\xA8"}, /* U+2028 */
			{"\xe2\x80\xa9", "\\xE2\\x80\\xA9"}, /* U+2029 */
			{"\xe2\x80\xaa", "\\xE2\\x80\\xAA"}, /* U+202A */
			{"\xe2\x80\xab", "\\xE2\\x80\\xAB"},
			{"\xe2\x80\xac", "\\xE2\\x80\\xAC"},
			{"\xe2\x80\xad", "\\xE2\\x80\\xAD"},
			{"\xe2\x80\xae", "\\xE2\\x80\\xAE"}, /* U+202E */
			{"\xe2\x81\xa6", "\\xE2\\x81\\xA6"}, /* U+2066 */
			{"\xe2\x81\xa7", "\\xE2\\x81\\xA7"},
			{"\xe2\x81\xa8", "\\xE2\\x81\\xA8"},
			{"\xe2\x81\xa9", "\\xE2\\x81\\xA9"}, /* U+2069 */
			{"\xef\xbb\xbf", "\\xEF\\xBB\\xBF"}, /* U+FEFF */
		};
		unsigned k;

		for (k = 0; k < sizeof cases / sizeof cases[0]; k++) {
			o = safe(cases[k].in, &cols);
			if (strcmp(o, cases[k].out) != 0)
				fprintf(stderr, "case %u: got %s\n", k, o);
			CHECK(strcmp(o, cases[k].out) == 0);
			free(o);
		}
		/* neighbours of the ranges are ordinary text and pass unchanged */
		{
			static const char *const plain[] = {
				"\xd8\x9b",         /* U+061B */
				"\xd8\x9d",         /* U+061D */
				"\xe2\x80\x8a",    /* U+200A hair space */
				"\xe2\x80\x90",    /* U+2010 hyphen */
				"\xe2\x80\xa7",    /* U+2027 */
				"\xe2\x80\xaf",    /* U+202F */
				"\xe2\x81\xa5",    /* U+2065 */
				"\xe2\x81\xaa",    /* U+206A */
				"\xef\xbb\xbe",    /* U+FEFE */
				"\xc2\xa0",         /* U+00A0 */
			};

			for (k = 0; k < sizeof plain / sizeof plain[0]; k++) {
				o = safe(plain[k], &cols);
				CHECK(strcmp(o, plain[k]) == 0);
				CHECK_EQ_INT(cols, 1);
				free(o);
			}
		}
		/* inside text, and the width of the escape is counted */
		o = safe("a\xe2\x80\xae" "b\xef\xbb\xbf" "c", &cols);
		CHECK(strcmp(o, "a\\xE2\\x80\\xAEb\\xEF\\xBB\\xBFc") == 0);
		CHECK_EQ_INT(cols, 1 + 12 + 1 + 12 + 1);
		free(o);
	}
	/* invalid UTF-8 is escaped byte by byte */
	o = safe("\xff\xc0\x80\xed\xa0\x80\xe2\x82", &cols);
	CHECK(strchr(o, '\xff') == NULL);
	CHECK(strstr(o, "\\xFF") != NULL);
	{
		const unsigned char *p;

		for (p = (const unsigned char *)o; *p != '\0'; p++)
			CHECK(*p >= 0x20 && *p < 0x7f);
	}
	free(o);
	/* never a raw byte below 0x20 whatever the input */
	{
		char in[256];
		int b;

		for (b = 1; b < 256; b++)
			in[b - 1] = (char)b;
		in[255] = '\0';
		o = safe(in, &cols);
		{
			const unsigned char *p;

			for (p = (const unsigned char *)o; *p != '\0'; p++)
				CHECK(*p >= 0x20 && *p != 0x7f);
		}
		free(o);
	}
}

/* ---------------- 04 ---------------- */

typedef struct cap {
	char *out, *err;
	size_t outlen, errlen;
	ntfsmac_cli_ctx ctx;
} cap;

static void cap_open(cap *c)
{
	memset(c, 0, sizeof *c);
	c->ctx.out = open_memstream(&c->out, &c->outlen);
	c->ctx.err = open_memstream(&c->err, &c->errlen);
	c->ctx.socket_path = "unused";
}

static void cap_close(cap *c)
{
	fclose(c->ctx.out);
	fclose(c->ctx.err);
}

static void cap_free(cap *c)
{
	free(c->out);
	free(c->err);
}

static void test_render(void)
{
	cap c;
	int rc;

	/* list: a table with a header; hostile text in a label is escaped */
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_LIST,
		"{\"ok\":true,\"volumes\":[{\"bsd\":\"disk4s1\",\"label\":\"Photos\",\"state\":\"Mounted\","
		"\"mount\":\"rw\",\"mountpoint\":\"/Volumes/Photos\",\"reason\":\"\"},"
		"{\"bsd\":\"disk5s1\",\"label\":\"E\\u001b[2Jvil\",\"state\":\"Failed\",\"mount\":\"none\","
		"\"mountpoint\":\"\",\"reason\":\"FLAG_DIRTY\"}]}");
	cap_close(&c);
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_OK);
	CHECK(strncmp(c.out, "BSD ", 4) == 0);
	CHECK(strstr(c.out, "disk4s1") != NULL && strstr(c.out, "Photos") != NULL);
	CHECK(strstr(c.out, "/Volumes/Photos") != NULL);
	CHECK(strchr(c.out, '\x1b') == NULL);
	CHECK(strstr(c.out, "E\\x1B[2Jvil") != NULL);
	CHECK(strstr(c.out, "FLAG_DIRTY") != NULL);
	CHECK_EQ_INT(c.errlen, 0);
	cap_free(&c);

	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_LIST, "{\"ok\":true,\"volumes\":[]}");
	cap_close(&c);
	CHECK_EQ_INT(rc, 0);
	CHECK(strcmp(c.out, "No NTFS volumes.\n") == 0);
	cap_free(&c);

	/* #9: status says when a restart left writable mounts mounted */
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_STATUS,
		"{\"ok\":true,\"volume\":{\"bsd\":\"disk4s1\"},\"restart_left_mounted\":2}");
	cap_close(&c);
	CHECK_EQ_INT(rc, 0);
	CHECK(strstr(c.out, "warning: 2 read/write volume(s) were left mounted since the last daemon start") != NULL);
	cap_free(&c);
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_STATUS, "{\"ok\":true,\"volume\":{\"bsd\":\"disk4s1\"}}");
	cap_close(&c);
	CHECK(strstr(c.out, "left mounted") == NULL);
	CHECK(strstr(c.out, "could not check") == NULL);
	cap_free(&c);
	/* T-M7-43: status says when the restart could not check every volume left open */
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_STATUS,
		"{\"ok\":true,\"volume\":{\"bsd\":\"disk4s1\"},\"restart_reconcile_incomplete\":true}");
	cap_close(&c);
	CHECK_EQ_INT(rc, 0);
	CHECK(strstr(c.out, "warning: the last daemon start could not check every volume left open by this Mac, "
			    "so a read/write volume may be mounted without a warning; `ntfsmac doctor` says more.\n") != NULL);
	cap_free(&c);
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_STATUS,
		"{\"ok\":true,\"volume\":{\"bsd\":\"disk4s1\"},\"restart_reconcile_incomplete\":false}");
	cap_close(&c);
	CHECK(strstr(c.out, "could not check") == NULL);
	cap_free(&c);

	/* status while the journal is busy (T-M7-14): a fixed text, not the raw code */
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_STATUS,
		"{\"ok\":false,\"error\":\"failed\",\"reason\":\"journal_busy\"}");
	cap_close(&c);
	CHECK(rc != NTFSMAC_CLI_EXIT_OK);
	CHECK(strstr(c.err, "busy with the session journal") != NULL);
	cap_free(&c);

	/* doctor (I-DMN-17, T-M4-11): one line per finding, with text; the conflicting bundle is named */
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_DOCTOR,
		"{\"ok\":true,\"findings\":[{\"code\":1,\"ok\":true,\"value\":0},"
		"{\"code\":2,\"ok\":true,\"value\":50500},{\"code\":3,\"ok\":false,\"value\":2},"
		"{\"code\":5,\"ok\":false,\"value\":0},{\"code\":9,\"ok\":false,\"value\":2},"
		"{\"code\":99,\"ok\":false,\"value\":7}]}");
	cap_close(&c);
	CHECK_EQ_INT(rc, 0);
	CHECK(strstr(c.out, "ok: macFUSE is installed.\n") != NULL);
	CHECK(strstr(c.out, "ok: macFUSE version 5.5.0 is supported.\n") != NULL);
	CHECK(strstr(c.out, "problem: The macFUSE file system extension is not approved") != NULL);
	CHECK(strstr(c.out, "problem: Paragon NTFS (ufsd_NTFS.fs) is installed. ntfsmac is passive") != NULL);
	CHECK(strstr(c.out, "problem: 2 volume(s) were left open by this Mac") != NULL);
	/* T-M7-146: chkdsk alone does not end the read-only state */
	CHECK(strstr(c.out, "Windows chkdsk /f has run and, after it, `sudo ntfsmac journal-clear` on this Mac.") != NULL);
	CHECK(strstr(c.out, "problem: finding 99 (value 7)\n") != NULL); /* an unknown code is shown, not hidden */
	CHECK(strstr(c.out, "code:") == NULL);                           /* not the raw dump */
	cap_free(&c);
	/* macFUSE version unreadable (value 0, not ok): not "0.0.0 is not supported" */
	{
		char b[256];

		CHECK(strcmp(ntfsmac_cli_doctor_text(2, false, 0, b, sizeof b), "The macFUSE version could not be read.") == 0);
		CHECK(strstr(ntfsmac_cli_doctor_text(2, false, 50300, b, sizeof b), "5.3.0 is not supported; install 5.5 or newer") != NULL);
		CHECK(strstr(ntfsmac_cli_doctor_text(2, false, -7, b, sizeof b), "could not be read") != NULL); /* negative */
		CHECK(strstr(ntfsmac_cli_doctor_text(9, false, -3, b, sizeof b), "0 volume(s)") != NULL);       /* negative count */
		CHECK(strstr(ntfsmac_cli_doctor_text(NTFSMAC_CLI_DOCTOR_JOURNAL_LARGE, false, 70000, b, sizeof b),
			      "70000 entries") != NULL); /* T-M7-15 */
		CHECK(strstr(ntfsmac_cli_doctor_text(NTFSMAC_CLI_DOCTOR_JOURNAL_LARGE, false, 70000, b, sizeof b),
			      "journal-clear") != NULL);
		CHECK(ntfsmac_cli_doctor_text(0, true, 0, b, sizeof b) == NULL);
		CHECK(ntfsmac_cli_doctor_text(-1, true, 0, b, sizeof b) == NULL);
		CHECK(ntfsmac_cli_doctor_text(1001, true, 0, b, sizeof b) == NULL);
		/* #9: a restart left writable mounts mounted */
		CHECK(strstr(ntfsmac_cli_doctor_text(NTFSMAC_CLI_DOCTOR_RECONCILE_LEFT_MOUNTED, true, 0, b, sizeof b), "No read/write volume was left mounted") != NULL);
		CHECK(strstr(ntfsmac_cli_doctor_text(NTFSMAC_CLI_DOCTOR_RECONCILE_LEFT_MOUNTED, false, 2, b, sizeof b), "2 read/write volume(s) were left mounted since the last daemon start") != NULL);
		CHECK(strstr(ntfsmac_cli_doctor_text(NTFSMAC_CLI_DOCTOR_RECONCILE_LEFT_MOUNTED, false, 2, b, sizeof b), "before you unplug its disk.") != NULL);
		/* T-M7-50: the library the worker loads; the path and the remedy, no command */
		CHECK(strstr(ntfsmac_cli_doctor_text(NTFSMAC_CLI_DOCTOR_LIBFUSE_ROOT_ONLY, true, 0, b, sizeof b), "Only root can replace the macFUSE library /usr/local/lib/libfuse.2.dylib") != NULL);
		CHECK(strstr(ntfsmac_cli_doctor_text(NTFSMAC_CLI_DOCTOR_LIBFUSE_ROOT_ONLY, false, 5, b, sizeof b), "/usr/local/lib/libfuse.2.dylib, or a folder on its path") != NULL);
		CHECK(strstr(ntfsmac_cli_doctor_text(NTFSMAC_CLI_DOCTOR_LIBFUSE_ROOT_ONLY, false, 5, b, sizeof b), "Give the folder to root") != NULL);
		CHECK(strstr(ntfsmac_cli_doctor_text(NTFSMAC_CLI_DOCTOR_LIBFUSE_ROOT_ONLY, false, 5, b, sizeof b), "sudo") == NULL);
		CHECK(strstr(ntfsmac_cli_doctor_text(NTFSMAC_CLI_DOCTOR_LIBFUSE_ROOT_ONLY, false, 8, b, sizeof b), "is missing") != NULL);
		CHECK(strstr(ntfsmac_cli_doctor_text(NTFSMAC_CLI_DOCTOR_LIBFUSE_ROOT_ONLY, false, 4, b, sizeof b), "is missing") != NULL);
		{
			static const long link_kinds[] = {1, 2, 3, 6, 7}, mode_kinds[] = {5, 9};
			size_t k;

			for (k = 0; k < sizeof link_kinds / sizeof link_kinds[0]; k++) {
				const char *t = ntfsmac_cli_doctor_text(NTFSMAC_CLI_DOCTOR_LIBFUSE_ROOT_ONLY, false, link_kinds[k], b, sizeof b);

				CHECK(strstr(t, "symbolic link that ntfsmac does not follow") != NULL);
				CHECK(strstr(t, "/usr/local/lib/libfuse.2.dylib") != NULL && strstr(t, "sudo") == NULL);
			}
			for (k = 0; k < sizeof mode_kinds / sizeof mode_kinds[0]; k++) {
				const char *t = ntfsmac_cli_doctor_text(NTFSMAC_CLI_DOCTOR_LIBFUSE_ROOT_ONLY, false, mode_kinds[k], b, sizeof b);

				CHECK(strstr(t, "Give the folder to root") != NULL);
				CHECK(strstr(t, "/usr/local/lib/libfuse.2.dylib") != NULL && strstr(t, "sudo") == NULL);
			}
		}
		/* T-M7-43: the restart could not check every volume left open; a fixed text per case */
		CHECK(strcmp(ntfsmac_cli_doctor_text(NTFSMAC_CLI_DOCTOR_RECONCILE_INCOMPLETE, true, 0, b, sizeof b),
			     "The last daemon start read the session journal and the list of mounted volumes "
			     "without an error.") == 0);
		CHECK(strcmp(ntfsmac_cli_doctor_text(NTFSMAC_CLI_DOCTOR_RECONCILE_INCOMPLETE, false, 2, b, sizeof b),
			     "2 session journal file(s) could not be read at the last daemon start, so their volumes "
			     "were not checked: a read/write volume may be mounted without a warning. Eject any NTFS "
			     "volume you did not mount before you unplug its disk.") == 0);
		CHECK(strcmp(ntfsmac_cli_doctor_text(NTFSMAC_CLI_DOCTOR_RECONCILE_INCOMPLETE, false, 0, b, sizeof b),
			     "The last daemon start could not read the session journal or the list of mounted volumes, "
			     "so it did not check the volumes left open by this Mac: a read/write volume may be mounted "
			     "without a warning. Eject any NTFS volume you did not mount before you unplug its disk.") == 0);
		/* T-M7-162, T-M7-163: each says what to do and where; "could not be determined" claims neither */
		for (unsigned k = 1; k <= 2; k++) {
			const char *t = ntfsmac_cli_doctor_text(NTFSMAC_CLI_DOCTOR_DISK_ACCESS, false, (long)k, b, sizeof b);

			CHECK(strstr(t, "/usr/local/libexec/ntfs-macos/ntfsmacd") != NULL);
			CHECK(strstr(t, "Privacy & Security > Full Disk Access") != NULL);
			CHECK(strstr(t, "remove it with the minus button and add it again") != NULL);
			CHECK(strstr(t, "run setup.sh of the release") != NULL); /* it needs no restart of the Mac */
			CHECK(strstr(t, k == 2 ? "refused" : "has no Full Disk Access") != NULL);
		}
		CHECK(strstr(ntfsmac_cli_doctor_text(NTFSMAC_CLI_DOCTOR_DISK_ACCESS, true, 0, b, sizeof b), "has Full Disk Access") != NULL);
		CHECK(strstr(ntfsmac_cli_doctor_text(NTFSMAC_CLI_DOCTOR_DISK_ACCESS, true, 3, b, sizeof b), "could not be determined") != NULL);
		for (unsigned k = 0; k <= 3; k++) {
			static const char *const says[] = {"could not be determined", "is enabled", "is not approved", "does not know"};
			const char *t = ntfsmac_cli_doctor_text(NTFSMAC_CLI_DOCTOR_MACFUSE_EXTENSION, k == 1, (long)k, b, sizeof b);

			CHECK(strstr(t, says[k]) != NULL);
			CHECK(k == 1 || strstr(t, "Login Items & Extensions > File System Extensions") != NULL);
		}
		CHECK(ntfsmac_cli_doctor_text(NTFSMAC_CLI_DOCTOR_DISK_ACCESS + 1, true, 0, b, sizeof b) == NULL);
		/* T-M7-06: the banner finding, one text per state; value = state * 1000 + status */
		CHECK(strstr(ntfsmac_cli_doctor_text(13, true, 0, b, sizeof b), "delivery is unknown") != NULL);
		CHECK(strstr(ntfsmac_cli_doctor_text(13, true, 1000, b, sizeof b), "was delivered") != NULL);
		CHECK(strstr(ntfsmac_cli_doctor_text(13, false, 2000, b, sizeof b), "could not be started") != NULL);
		CHECK(strstr(ntfsmac_cli_doctor_text(13, false, 3001, b, sizeof b), "sudo refused it") != NULL);
		CHECK(strstr(ntfsmac_cli_doctor_text(13, false, 4000, b, sizeof b), "timed out after 10 seconds") != NULL);
		CHECK(strstr(ntfsmac_cli_doctor_text(13, false, 5127, b, sizeof b), "exited with status 127.") != NULL);
		CHECK(strstr(ntfsmac_cli_doctor_text(13, true, 5011, b, sizeof b), "turned off in System Settings") != NULL);
		CHECK(strstr(ntfsmac_cli_doctor_text(13, false, 5013, b, sizeof b), "may not have been shown") != NULL);
		CHECK(strstr(ntfsmac_cli_doctor_text(13, false, 9000, b, sizeof b), "not known") != NULL);
		CHECK(strstr(ntfsmac_cli_doctor_text(13, false, -5, b, sizeof b), "delivery is unknown") != NULL);
	}
	/* U-CTL-CLI-16: a daemon from before T-M7-168 sends no names; the text is the same with any or none */
	{
		cap n;

		cap_open(&c);
		rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_DOCTOR,
			"{\"ok\":true,\"findings\":[{\"code\":1,\"ok\":true,\"value\":0},{\"code\":9,\"ok\":false,\"value\":2},"
			"{\"code\":99,\"ok\":false,\"value\":7}]}");
		cap_close(&c);
		cap_open(&n);
		CHECK_EQ_INT(ntfsmac_cli_render(&n.ctx, NTFSMAC_CTL_CMD_DOCTOR,
			"{\"ok\":true,\"findings\":[{\"code\":1,\"ok\":true,\"value\":0,\"name\":\"macfuse_installed\"},"
			"{\"code\":9,\"ok\":false,\"value\":2,\"name\":\"journal_entries\"},"
			"{\"code\":99,\"ok\":false,\"value\":7,\"name\":\"unknown\"}]}"), rc);
		cap_close(&n);
		CHECK(strstr(c.out, "ok: macFUSE is installed.\n") != NULL);
		CHECK(strcmp(c.out, n.out) == 0 && strcmp(c.err, n.err) == 0);
		cap_free(&c);
		cap_free(&n);
	}
	/* codes outside 1..1000 or below 1 are not findings: the reply is dumped, nothing is half printed */
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_DOCTOR,
		"{\"ok\":true,\"findings\":[{\"code\":1,\"ok\":true,\"value\":0},{\"code\":1001,\"ok\":true,\"value\":0}]}");
	cap_close(&c);
	CHECK_EQ_INT(rc, 0);
	CHECK(strstr(c.out, "code: 1001") != NULL && strstr(c.out, "macFUSE is installed") == NULL);
	cap_free(&c);
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_DOCTOR, "{\"ok\":true,\"findings\":[{\"code\":0,\"ok\":true,\"value\":0}]}");
	cap_close(&c);
	CHECK(strstr(c.out, "code: 0") != NULL);
	cap_free(&c);
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_DOCTOR, "{\"ok\":true,\"findings\":[{\"code\":-4,\"ok\":true,\"value\":-2}]}");
	cap_close(&c);
	CHECK(strstr(c.out, "code: -4") != NULL);
	cap_free(&c);
	/* a reply that is not in the shape of findings is still shown (as a dump), never dropped */
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_DOCTOR, "{\"ok\":true,\"findings\":[{\"code\":\"x\"}]}");
	cap_close(&c);
	CHECK_EQ_INT(rc, 0);
	CHECK(strstr(c.out, "code: x") != NULL);
	cap_free(&c);

	/* status: a dump; reason codes get their text; strings are safe */
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_STATUS,
		"{\"ok\":true,\"volume\":{\"bsd\":\"disk4s1\",\"state\":\"Mounted\",\"mount\":\"ro\"},"
		"\"probe\":{\"state\":\"dirty_flag\",\"reason_codes\":[\"FLAG_DIRTY\",\"WHAT_IS_THIS\"],"
		"\"nonnfc_paths\":[\"a\\u001bb\"],\"serial\":\"0x00000000DEADBEEF\",\"nonnfc_count\":1,"
		"\"is_ntfs\":true,\"x\":null}}");
	cap_close(&c);
	CHECK_EQ_INT(rc, 0);
	CHECK(strstr(c.out, "volume:\n  bsd: disk4s1\n") != NULL);
	CHECK(strstr(c.out, "FLAG_DIRTY: The volume is marked dirty") != NULL);
	CHECK(strstr(c.out, "WHAT_IS_THIS\n") != NULL); /* unknown code: shown, without text */
	CHECK(strstr(c.out, "a\\x1Bb") != NULL);
	CHECK(strstr(c.out, "is_ntfs: yes") != NULL);
	CHECK(strchr(c.out, '\x1b') == NULL);
	CHECK(strstr(c.out, "ok:") == NULL);
	cap_free(&c);

	/* T-M7-23: a volume that waits for a user at the console says so; T-M7-77: every reason does */
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_STATUS,
		"{\"ok\":true,\"volume\":{\"bsd\":\"disk4s1\",\"state\":\"Failed\",\"reason\":\"no_console_user\"}}");
	cap_close(&c);
	CHECK_EQ_INT(rc, 0);
	CHECK(strstr(c.out, "  reason: no_console_user: No user is logged in") != NULL);
	CHECK(strstr(c.out, "attached when a user logs in") != NULL);
	cap_free(&c);
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_STATUS,
		"{\"ok\":true,\"volume\":{\"bsd\":\"disk4s1\",\"state\":\"Failed\",\"reason\":\"macfuse\"}}");
	cap_close(&c);
	/* the product's name keeps its small letter at the start of the sentence */
	CHECK(strstr(c.out, "  reason: macfuse: macFUSE is missing, too old, or its file system extension is "
			    "turned off; run ntfsmac doctor.\n") != NULL);
	cap_free(&c);
	/* a word that no table knows stays bare, and is printed safely */
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_STATUS,
		"{\"ok\":true,\"volume\":{\"bsd\":\"disk4s1\",\"state\":\"Failed\",\"reason\":\"odd\\u001bword\"}}");
	cap_close(&c);
	CHECK(strstr(c.out, "  reason: odd\\x1Bword\n") != NULL);
	cap_free(&c);
	{
		char buf[NTFSMAC_CLI_TEXT_MAX];

		CHECK(ntfsmac_cli_vreason_text(NULL, buf, sizeof buf) == NULL);
		CHECK(ntfsmac_cli_vreason_text("", buf, sizeof buf) == NULL);
		CHECK(ntfsmac_cli_vreason_text("nope", buf, sizeof buf) == NULL);
	}
	/* the reasons that `list` explains under its table: a wait and no action, or a repair by ntfsmac */
	CHECK(ntfsmac_report_reason_noted("no_console_user") && ntfsmac_report_reason_noted("unmount_running"));
	CHECK(ntfsmac_report_reason_noted("stopping")); /* T-M7-28 */
	CHECK(!ntfsmac_report_reason_noted("passive_mode")); /* promises nothing at login */
	CHECK(!ntfsmac_report_reason_noted("probe_failed") && !ntfsmac_report_reason_noted("macfuse"));
	CHECK(!ntfsmac_report_reason_noted(NULL) && !ntfsmac_report_reason_noted("nope"));

	/* T-M7-23 review: list keeps its columns and adds one note per such reason, under the table */
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_LIST,
		"{\"ok\":true,\"volumes\":[{\"bsd\":\"disk4s1\",\"label\":\"A\",\"state\":\"Failed\","
		"\"reason\":\"no_console_user\"},{\"bsd\":\"disk5s1\",\"label\":\"B\",\"state\":\"Failed\","
		"\"reason\":\"no_console_user\"},{\"bsd\":\"disk6s1\",\"label\":\"C\",\"state\":\"Failed\","
		"\"reason\":\"macfuse\"}]}");
	cap_close(&c);
	CHECK_EQ_INT(rc, 0);
	CHECK(strncmp(c.out, "BSD      LABEL  STATE   MOUNT  MOUNTPOINT  REASON\n", 50) == 0);
	CHECK(strstr(c.out, "\ndisk4s1  A      Failed  -      -           no_console_user\n") != NULL);
	CHECK(strstr(c.out, "\ndisk6s1  C      Failed  -      -           macfuse\n") != NULL);
	{
		const char *n = strstr(c.out, "\nno_console_user: No user is logged in");

		CHECK(n != NULL && strstr(n + 2, "no_console_user: No user") == NULL); /* once */
		CHECK(n != NULL && strstr(n, "disk") == NULL); /* the notes are the last lines */
	}
	CHECK(strstr(c.out, "macfuse:") == NULL);
	cap_free(&c);

	/* T-M7-141: and for the two that ntfsmac itself can repair, with the repair */
	CHECK(ntfsmac_report_reason_noted("mirror_split") && ntfsmac_report_reason_noted("marker_interrupted"));
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_LIST,
		"{\"ok\":true,\"volumes\":[{\"bsd\":\"disk4s1\",\"label\":\"A\",\"state\":\"Failed\","
		"\"reason\":\"mirror_split\"},{\"bsd\":\"disk5s1\",\"label\":\"B\",\"state\":\"Mounted\","
		"\"mount\":\"ro\",\"reason\":\"marker_interrupted\"}]}");
	cap_close(&c);
	CHECK_EQ_INT(rc, 0);
	CHECK(strstr(c.out, "\nmirror_split: An update of the volume's file table was interrupted; run `ntfsmac repair "
			    "--sync-mirror`, or chkdsk on Windows.\n") != NULL);
	CHECK(strstr(c.out, "\nmarker_interrupted: Marking the volume was interrupted; mounted read-only. If it "
			    "does not mount again, run `ntfsmac repair --sync-mirror`") != NULL);
	cap_free(&c);

	/*
	 * U-CTL-CLI-08 (T-M7-60): a volume that is Unmounting (its unmount may still be writing data)
	 * tells the user not to unplug the disk, in `list` and in `status`; a `mount` and a second
	 * `unmount` get a text of their own, once (no second line with the volume reason's text)
	 */
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_LIST,
		"{\"ok\":true,\"volumes\":[{\"bsd\":\"disk4s1\",\"label\":\"A\",\"state\":\"Unmounting\","
		"\"mount\":\"rw\",\"mountpoint\":\"/Volumes/A\",\"reason\":\"unmount_running\"}]}");
	cap_close(&c);
	CHECK_EQ_INT(rc, 0);
	CHECK(strstr(c.out, "\ndisk4s1  A      Unmounting  rw     /Volumes/A  unmount_running\n") != NULL);
	CHECK(strstr(c.out, "\nunmount_running: The volume is being unmounted, and its data may still be "
			    "being written to the disk. Do not unplug the disk") != NULL);
	/* T-M7-177: the end of Unmounting alone does not say that the disk may be unplugged */
	CHECK(strstr(c.out, "Do not unplug the disk " UNPLUG_WHILE) != NULL);
	CHECK(strstr(c.out, "no longer shows") == NULL);
	CHECK(strstr(c.out, "also look for the notification that all data was written; macOS may not show it") != NULL);
	cap_free(&c);
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_STATUS,
		"{\"ok\":true,\"volume\":{\"bsd\":\"disk4s1\",\"state\":\"Unmounting\",\"reason\":\"unmount_running\"}}");
	cap_close(&c);
	CHECK_EQ_INT(rc, 0);
	CHECK(strstr(c.out, "  reason: unmount_running: The volume is being unmounted") != NULL);
	CHECK(strstr(c.out, "Do not unplug the disk " UNPLUG_WHILE) != NULL);
	cap_free(&c);
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_MOUNT,
				"{\"ok\":false,\"error\":\"failed\",\"reason\":\"unmount_running\"}");
	cap_close(&c);
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_FAILED);
	CHECK(strncmp(c.err, "ntfsmac: An unmount of this volume is still running, so it cannot be mounted now. "
			     "Try again when", 96) == 0);
	CHECK(strstr(c.err, "Do not unplug the disk now.") != NULL);
	CHECK(strstr(c.err, "(reason: unmount_running)\n") != NULL);
	CHECK(strstr(c.err, "  unmount_running:") == NULL);
	CHECK_EQ_INT(c.outlen, 0);
	cap_free(&c);
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_UNMOUNT,
				"{\"ok\":false,\"error\":\"failed\",\"reason\":\"unmount_running\"}");
	cap_close(&c);
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_FAILED);
	CHECK(strncmp(c.err, "ntfsmac: The volume is already unmounting.", 42) == 0);
	CHECK(strstr(c.err, "do not unplug the disk " UNPLUG_WHILE) != NULL); /* T-M7-177 */
	CHECK(strstr(c.err, "no longer shows") == NULL);
	CHECK(strstr(c.err, "  unmount_running:") == NULL);
	cap_free(&c);
	CHECK(ntfsmac_cli_gate_text_cmd(NTFSMAC_CTL_CMD_LIST, "unmount_running") == NULL);
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_LIST,
		"{\"ok\":true,\"volumes\":[{\"bsd\":\"disk4s1\",\"state\":\"Mounted\",\"mount\":\"rw\"}]}");
	cap_close(&c);
	CHECK(strchr(strchr(c.out, '\n') + 1, '\n') != NULL && strchr(strchr(c.out, '\n') + 1, '\n')[1] == '\0');
	cap_free(&c);

	/* refusals: text from our tables, on stderr, exit 1 */
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_JOURNAL_CLEAR,
				"{\"ok\":false,\"error\":\"denied\",\"reason\":\"spawned_process\"}");
	cap_close(&c);
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_FAILED);
	CHECK(strstr(c.err, "started") != NULL);
	CHECK_EQ_INT(c.outlen, 0);
	cap_free(&c);

	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_MOUNT,
				"{\"ok\":false,\"error\":\"failed\",\"reason\":\"MFTMIRR_STALE\"}");
	cap_close(&c);
	CHECK_EQ_INT(rc, 1);
	CHECK(strstr(c.err, "MFTMIRR_STALE: The backup copy") != NULL);
	cap_free(&c);

	/* T-M7-28: a `mount` refused while the daemon stops says what to do */
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_MOUNT,
				"{\"ok\":false,\"error\":\"failed\",\"reason\":\"stopping\"}");
	cap_close(&c);
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_FAILED);
	CHECK(strcmp(c.err, "ntfsmac: The daemon is stopping; try again after it starts. (reason: stopping)\n") == 0);
	CHECK_EQ_INT(c.outlen, 0);
	cap_free(&c);

	/* T-M7-11: a disk that is not NTFS is named as such */
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_MOUNT,
				"{\"ok\":false,\"error\":\"failed\",\"reason\":\"not_ntfs\"}");
	cap_close(&c);
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_FAILED);
	CHECK(strstr(c.err, "The volume is not NTFS") != NULL);
	CHECK_EQ_INT(c.outlen, 0);
	cap_free(&c);

	/* T-M7-38: a busy unmount names the cause, the holder's pid (a number > 0 only) and --force */
	{
		static const char *const busy[] = {
			"{\"ok\":false,\"error\":\"failed\",\"status\":\"busy\",\"busy_pid\":812}",
			"{\"ok\":false,\"error\":\"failed\",\"status\":\"busy\",\"busy_pid\":0}",
			"{\"ok\":false,\"error\":\"failed\",\"status\":\"busy\",\"busy_pid\":\"812\"}",
			"{\"ok\":false,\"error\":\"failed\",\"status\":\"busy\",\"busy_pid\":-3}",
			"{\"ok\":false,\"error\":\"failed\",\"status\":\"busy\",\"busy_pid\":99999999999999999999}",
			"{\"ok\":false,\"error\":\"failed\",\"status\":\"busy\",\"busy_pid\":4294967296}",
			"{\"ok\":false,\"error\":\"failed\",\"status\":\"busy\",\"busy_pid\":8.5}",
			"{\"ok\":false,\"error\":\"failed\",\"status\":\"busy\"}",
		};
		size_t k;

		for (k = 0; k < sizeof busy / sizeof busy[0]; k++) {
			cap_open(&c);
			rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_UNMOUNT, busy[k]);
			cap_close(&c);
			CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_FAILED);
			CHECK(strstr(c.err, "The volume is in use, so it was not unmounted.") != NULL);
			CHECK(strstr(c.err, "ntfsmac unmount --force") != NULL);
			CHECK((strstr(c.err, "Process 812 has a file open on it.") != NULL) == (k == 0));
			CHECK(strstr(c.err, "Process") == NULL || k == 0);
			CHECK(strstr(c.err, "request failed") == NULL);
			CHECK_EQ_INT(c.outlen, 0);
			cap_free(&c);
		}
	}
	/* T-M7-38: passive mode names the other driver */
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_MOUNT,
				"{\"ok\":false,\"error\":\"denied\",\"reason\":\"passive_mode\"}");
	cap_close(&c);
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_FAILED);
	CHECK(strstr(c.err, "Another NTFS driver is installed, so ntfsmac does not mount volumes.") != NULL);
	CHECK(strstr(c.err, "ntfsmac doctor") != NULL);
	CHECK(strstr(c.err, "was refused") == NULL);
	CHECK_EQ_INT(c.outlen, 0);
	cap_free(&c);
	/* T-M7-77: a likely first failure names macFUSE and the command that says more */
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_MOUNT,
				"{\"ok\":false,\"error\":\"failed\",\"reason\":\"macfuse\"}");
	cap_close(&c);
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_FAILED);
	CHECK(strcmp(c.err, "ntfsmac: macFUSE is missing, too old, or its file system extension is turned off; "
			    "run ntfsmac doctor. (reason: macfuse)\n") == 0);
	cap_free(&c);
	/* `binding` is about the mount here, and about the device of the request in a refused repair */
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_MOUNT,
				"{\"ok\":false,\"error\":\"failed\",\"reason\":\"binding\"}");
	cap_close(&c);
	CHECK(strcmp(c.err, "ntfsmac: The disk changed while it was being checked. (reason: binding)\n") == 0);
	cap_free(&c);
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_REPAIR,
				"{\"ok\":false,\"error\":\"denied\",\"reason\":\"binding\"}");
	cap_close(&c);
	CHECK(strcmp(c.err, "ntfsmac: The device is not the volume that was checked (or another driver has it "
			    "mounted).\n") == 0);
	cap_free(&c);
	/*
	 * T-M7-37: a failed mount whose first line is a gate text keeps the token, once; the volume
	 * dump leaves out the same reason
	 */
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_MOUNT,
				"{\"ok\":false,\"error\":\"failed\",\"reason\":\"probe_failed\",\"volume\":{\"bsd\":\"disk4s1\","
				"\"state\":\"Failed\",\"reason\":\"probe_failed\"}}");
	cap_close(&c);
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_FAILED);
	CHECK(strcmp(c.err, "ntfsmac: The volume could not be checked just now (is it mounted by another "
			    "driver?). (reason: probe_failed)\nvolume:\n  bsd: disk4s1\n  state: Failed\n") == 0);
	cap_free(&c);
	/*
	 * the other commands print as before: journal_clear refused with a gate reason gets the
	 * gate's text alone; a probe reason keeps its second line
	 */
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_JOURNAL_CLEAR,
				"{\"ok\":false,\"error\":\"denied\",\"reason\":\"hiberfile\"}");
	cap_close(&c);
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_FAILED);
	CHECK(strcmp(c.err, "ntfsmac: The volume holds an active Windows hibernation file. Shut Windows down "
			    "fully.\n") == 0);
	cap_free(&c);
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_REPAIR,
				"{\"ok\":false,\"error\":\"failed\",\"status\":\"denied\",\"reason\":\"HIBER_SIGNATURE\"}");
	cap_close(&c);
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_FAILED);
	CHECK(strcmp(c.err, "ntfsmac: The request failed. (status: denied)\n"
			    "  HIBER_SIGNATURE: Windows hibernation data is present on the volume.\n") == 0);
	cap_free(&c);
	/* T-M7-38: wrong_state has a text for each command */
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_MOUNT,
				"{\"ok\":false,\"error\":\"failed\",\"reason\":\"wrong_state\"}");
	cap_close(&c);
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_FAILED);
	CHECK(strstr(c.err, "ntfsmac: The volume is already mounted or is being mounted or unmounted. "
			    "See `ntfsmac list`. (reason: wrong_state)\n") != NULL); /* T-M7-37: the token too */
	CHECK_EQ_INT(c.outlen, 0);
	cap_free(&c);
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_UNMOUNT,
				"{\"ok\":false,\"error\":\"failed\",\"reason\":\"wrong_state\"}");
	cap_close(&c);
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_FAILED);
	CHECK(strstr(c.err, "ntfsmac: The volume is not mounted by ntfsmac. See `ntfsmac list`.\n") != NULL);
	CHECK_EQ_INT(c.outlen, 0);
	cap_free(&c);
	/* T-M7-174: the disk is another one than the request named: one text for both commands */
#define DISK_CHANGED_TEXT                                                                                   \
	"The disk that has this name now is not the one that was asked for, or the daemon could not tell. " \
	"The request was not carried out. See `ntfsmac list`."
	for (int k = 0; k < 2; k++) {
		cap_open(&c);
		rc = ntfsmac_cli_render(&c.ctx, k == 0 ? NTFSMAC_CTL_CMD_MOUNT : NTFSMAC_CTL_CMD_UNMOUNT,
					"{\"ok\":false,\"error\":\"failed\",\"reason\":\"disk_changed\"}");
		cap_close(&c);
		CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_FAILED);
		CHECK(strcmp(c.err, k == 0 ? "ntfsmac: " DISK_CHANGED_TEXT " (reason: disk_changed)\n"
					   : "ntfsmac: " DISK_CHANGED_TEXT "\n") == 0);
		CHECK_EQ_INT(c.outlen, 0);
		cap_free(&c);
	}
	/* T-M7-38: a reason or status word that no table knows is printed escaped after the generic text */
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_MOUNT,
				"{\"ok\":false,\"error\":\"failed\",\"reason\":\"odd\\u001b[2Jword\"}");
	cap_close(&c);
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_FAILED);
	CHECK(strcmp(c.err, "ntfsmac: The request failed. (reason: odd\\x1B[2Jword)\n") == 0);
	CHECK(strchr(c.err, '\x1b') == NULL);
	cap_free(&c);
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_LIST,
				"{\"ok\":false,\"error\":\"failed\",\"status\":\"timeout\"}");
	cap_close(&c);
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_FAILED);
	CHECK(strcmp(c.err, "ntfsmac: The request failed. (status: timeout)\n") == 0);
	cap_free(&c);
	/* T-M7-171: the words of `status` are shown in the same way */
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_MOUNT,
				"{\"ok\":false,\"error\":\"failed\",\"status\":\"io_error\"}");
	cap_close(&c);
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_FAILED);
	CHECK(strcmp(c.err, "ntfsmac: The request failed. (status: io_error)\n") == 0);
	cap_free(&c);
	/* "busy" of another command than unmount has no text of its own: shown as it came */
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_MOUNT,
				"{\"ok\":false,\"error\":\"failed\",\"status\":\"busy\",\"busy_pid\":9}");
	cap_close(&c);
	CHECK(strcmp(c.err, "ntfsmac: The request failed. (status: busy)\n") == 0);
	cap_free(&c);

	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_DOCTOR, "{\"ok\":false,\"error\":\"not_implemented\"}");
	cap_close(&c);
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_UNAVAILABLE);
	cap_free(&c);
	/* the status word of not_implemented repeats the text: not shown */
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_DOCTOR,
				"{\"ok\":false,\"error\":\"not_implemented\",\"status\":\"not_implemented\"}");
	cap_close(&c);
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_UNAVAILABLE);
	CHECK(strcmp(c.err, "ntfsmac: The daemon does not implement this command yet.\n") == 0);
	cap_free(&c);

	/* an error code we do not know is shown safely */
	cap_open(&c);
	rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_DOCTOR, "{\"ok\":false,\"error\":\"x\\u001by\"}");
	cap_close(&c);
	CHECK_EQ_INT(rc, 1);
	CHECK(strchr(c.err, '\x1b') == NULL);
	cap_free(&c);

	/* not a reply */
	{
		static const char *const junk[] = {"", "garbage", "[]", "{}", "{\"ok\":1}", "{\"ok\":true",
						   "{\"ok\":true}{}", "null"};
		size_t i;

		for (i = 0; i < sizeof junk / sizeof junk[0]; i++) {
			cap_open(&c);
			rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_LIST, junk[i]);
			cap_close(&c);
			CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_UNAVAILABLE);
			cap_free(&c);
		}
	}

	/* the JSON reader's limits: deep nesting and many nodes do not crash */
	{
		char deep[200];
		size_t i;

		for (i = 0; i < 100; i++)
			deep[i] = '[';
		for (i = 0; i < 100; i++)
			deep[100 + i] = ']';
		CHECK(json_parse(deep, 200) == NULL);
	}

	/* escapes of characters of 2, 3 and 4 bytes, each with text behind it: the exact bytes */
	{
		static const char reply[] = "{\"ok\":true,\"label\":\"a\\u00e9b\\u20ACc\\ud83d\\uDE00d\"}";
		json_doc *d = json_parse(reply, strlen(reply));
		const char *label;

		REQUIRE(d != NULL);
		label = json_member_str(json_root(d), "label");
		CHECK(label != NULL && strcmp(label, "a\xc3\xa9" "b\xe2\x82\xac" "c\xf0\x9f\x98\x80" "d") == 0);
		json_free(d);
	}

	/* a byte that is no hex digit, at each place of an escape: no reply */
	{
		static const char *const bad[] = {"\\ug0e9", "\\u0ge9", "\\u00g9", "\\u00eg", "\\ud83d\\uDE0g"};
		size_t i;

		for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
			char reply[64];
			int n = snprintf(reply, sizeof reply, "{\"ok\":true,\"label\":\"%s\"}", bad[i]);
			json_doc *d = json_parse(reply, (size_t)n);

			CHECK(d == NULL);
			json_free(d);
		}
	}
}

/* ---------------- 09 ---------------- */

/*
 * U-CTL-CLI-09 (T-M7-77; T-M7-141: also the words of a volume that is mounted read-only or was
 * refused): walk the reasons of a volume. The first line of a failed `mount`
 * is a sentence that tells the reason, then the token in brackets; `status` has the token, a colon
 * and a sentence. A new reason without a text fails here.
 */
static void test_vreasons(void)
{
	const char *t;
	size_t i;

	for (i = 0; (t = ntfsmac_report_reason_word(i)) != NULL; i++) {
		char reply[256], tail[80], head[80];
		const char *nl, *at;
		cap c;
		int rc;

		CHECK(t[0] != '\0');
		snprintf(reply, sizeof reply, "{\"ok\":false,\"error\":\"failed\",\"reason\":\"%s\"}", t);
		snprintf(tail, sizeof tail, ". (reason: %s)\n", t);
		cap_open(&c);
		rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_MOUNT, reply);
		cap_close(&c);
		CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_FAILED);
		CHECK_EQ_INT(c.outlen, 0);
		nl = strchr(c.err, '\n');
		at = strstr(c.err, tail);
		/* one line: "ntfsmac: <sentence>. (reason: <token>)" */
		if (strstr(c.err, "The request failed") != NULL || at == NULL || nl != at + strlen(tail) - 1 ||
		    nl[1] != '\0')
			fprintf(stderr, "mount, reason %s: %s", t, c.err);
		CHECK(strncmp(c.err, "ntfsmac: ", 9) == 0 && strstr(c.err, "The request failed") == NULL);
		CHECK(at != NULL && nl == at + strlen(tail) - 1 && nl[1] == '\0');
		CHECK(at != NULL && memchr(c.err + 9, ' ', (size_t)(at - c.err) - 9) != NULL);
		cap_free(&c);

		snprintf(reply, sizeof reply,
			 "{\"ok\":true,\"volume\":{\"bsd\":\"disk4s1\",\"state\":\"Failed\",\"reason\":\"%s\"}}", t);
		snprintf(head, sizeof head, "\n  reason: %s: ", t);
		cap_open(&c);
		rc = ntfsmac_cli_render(&c.ctx, NTFSMAC_CTL_CMD_STATUS, reply);
		cap_close(&c);
		CHECK_EQ_INT(rc, 0);
		at = strstr(c.out, head);
		if (at == NULL)
			fprintf(stderr, "status, reason %s: no text\n", t);
		CHECK(at != NULL && strchr(at + strlen(head), ' ') != NULL);
		CHECK(c.outlen > 2 && strcmp(c.out + c.outlen - 2, ".\n") == 0);
		cap_free(&c);
	}
	CHECK(i > (size_t)NTFSMAC_VREASON_COUNT_); /* report_test.c: each token of the enums is in the table */
}

/* ---------------- 11 ---------------- */

/* Is `w` in the first column of a table row under the heading `head` of the document? How many times? */
static int doc_has(const char *doc, const char *head, const char *w)
{
	const char *at = strstr(doc, head), *end;
	char row[160]; /* a longer word would be cut, and gcc refuses that (-Wformat-truncation) */
	int n = 0;

	if (at == NULL)
		return 0;
	end = strstr(at + strlen(head), "\n## ");
	snprintf(row, sizeof row, "\n| `%s` |", w);
	while ((at = strstr(at, row)) != NULL && (end == NULL || at < end)) {
		n++;
		at++;
	}
	return n;
}

static int doc_rows(const char *doc, const char *head)
{
	const char *at = strstr(doc, head), *end;
	int n = 0;

	if (at == NULL)
		return 0;
	end = strstr(at + strlen(head), "\n## ");
	while ((at = strstr(at, "\n|")) != NULL && (end == NULL || at < end)) {
		n++;
		at++;
	}
	return n - 2; /* without the two lines of the head; every other row counts, also one without a word */
}

static void doc_want(const char *doc, const char *head, const char *w)
{
	int n = doc_has(doc, head, w);

	if (n != 1)
		fprintf(stderr, "docs/REASONS.md: %d rows for `%s` under \"%s\", want 1\n", n, w, head + 1);
	CHECK_EQ_INT(n, 1);
}

/*
 * U-CTL-CLI-11 (T-M7-141): each word of the code has one row in its table of docs/REASONS.md, and the
 * tables have no other row. The same for the words in `status`, the names of the `doctor` findings and their causes.
 */
static void test_reasons_doc(void)
{
	static const char vol[] = "\n## Reasons of a volume\n", cmd[] = "\n## Reasons of a refused command\n",
			  status[] = "\n## Words in `status` of a failed reply\n",
			  find[] = "\n## Findings of `ntfsmac doctor`\n", cause[] = "\n## Causes of a finding\n";
	static const char *const st[] = {
#define X(id, word) word,
		NTFSMAC_CTL_STATUS_LIST(X) NTFSMAC_CTL_STATUS_UNKNOWN
#undef X
	};
	static const char *const op[] = {
#define X(member, word, c) word,
		NTFSMAC_CTL_OP_WORD_LIST(X)
#undef X
	};
	FILE *f = fopen(NTFSMAC_REASONS_DOC, "r");
	static char doc[65536];
	const char *w;
	size_t i, k, len;
	int rows;

	CHECK(f != NULL);
	if (f == NULL)
		return;
	len = fread(doc, 1, sizeof doc - 1, f);
	fclose(f);
	CHECK(len > 0 && len < sizeof doc - 1);
	doc[len] = '\0';

	for (i = 0; (w = ntfsmac_report_reason_word(i)) != NULL; i++)
		doc_want(doc, vol, w);
	CHECK_EQ_INT(doc_rows(doc, vol), (int)i);

	for (i = 0; (w = ntfsmac_cli_gate_word(i)) != NULL; i++)
		doc_want(doc, cmd, w);
	rows = (int)i;
	/* the words that the daemon makes from an enum: each has a text here, and so a row */
	for (i = 1; i < 64; i++) {
		const char *g = ntfsmac_priv_gate_name((ntfsmac_policy_gate)i);
		const char *e = ntfsmac_priv_write_reason((ntfsmac_volmark_effect)(i - 1)); /* from 0 */

		if (ntfsmac_cli_gate_text(g) == NULL || (e != NULL && ntfsmac_cli_gate_text(e) == NULL))
			fprintf(stderr, "no text for %s or %s\n", g, e != NULL ? e : "-");
		CHECK(ntfsmac_cli_gate_text(g) != NULL && (e == NULL || ntfsmac_cli_gate_text(e) != NULL));
	}
	for (i = 0; i < NTFSMAC_CTL_REFUSE_COUNT_; i++, rows++)
		doc_want(doc, cmd, ntfsmac_ctl_refusal_name((ntfsmac_ctl_refusal)i));
	for (i = 0; i < sizeof op / sizeof op[0]; i++) {
		bool counted = ntfsmac_cli_gate_text(op[i]) != NULL;

		for (k = 0; k < i && !counted; k++) /* a word is in the list once per command */
			counted = strcmp(op[k], op[i]) == 0;
		doc_want(doc, cmd, op[i]);
		if (!counted)
			rows++;
	}
	CHECK_EQ_INT(doc_rows(doc, cmd), rows);

	for (i = 0; i < sizeof st / sizeof st[0]; i++) /* T-M7-171 */
		doc_want(doc, status, st[i]);
	CHECK_EQ_INT(doc_rows(doc, status), (int)i);

	/* the names of the `doctor` findings, each in the row of its code (T-M7-168); 1000: the most that the CLI takes */
	for (k = 1, rows = 0; k <= 1000; k++) {
		char row[80];

		w = ntfsmac_report_doctor_name((int)k);
		if (strcmp(w, "unknown") == 0)
			continue; /* the numbers can have a gap */
		rows++;
		doc_want(doc, find, w);
		snprintf(row, sizeof row, "\n| `%s` | %zu |", w, k);
		CHECK(strstr(doc, row) != NULL);
	}
	CHECK(rows >= (int)NTFSMAC_DOCTOR_DISK_ACCESS);
	CHECK_EQ_INT(doc_rows(doc, find), rows);

	/*
	 * T-M7-178: each cause in one row, with its finding, `ok` and the lowest `value` that gives it, except where
	 * `value` is a count or a version. 9999: more than any `value` with a word of its own
	 */
	for (k = 1, rows = 0; k <= NTFSMAC_DOCTOR_DISK_ACCESS; k++) {
		const char *seen[32];
		size_t n = 0;
		long v;

		for (v = 0; v < 9999; v++) {
			ntfsmac_doctor_finding d = {(int)k, false, v};
			bool ok, number;
			char row[128];

			w = ntfsmac_report_doctor_cause(&d);
			if (w == NULL || strcmp(w, "unknown") == 0)
				continue;
			for (i = 0; i < n && strcmp(seen[i], w) != 0; i++)
				;
			if (i < n)
				continue;
			REQUIRE(n < sizeof seen / sizeof seen[0]);
			seen[n++] = w;
			rows++;
			/* the three that are no problem: nothing was sent yet, turned off by the user, and the access is not known */
			ok = strcmp(w, "none_sent") == 0 ||
			     (k == NTFSMAC_DOCTOR_NOTIFY_DELIVERY && strcmp(w, "turned_off") == 0) ||
			     (k == NTFSMAC_DOCTOR_DISK_ACCESS && strcmp(w, "not_determined") == 0);
			number = strcmp(w, "too_old") != 0 && strcmp(w, "entries_skipped") != 0;
			snprintf(row, sizeof row, "%s` | `%s", ntfsmac_report_doctor_name((int)k), w);
			doc_want(doc, cause, row);
			snprintf(row, sizeof row, "\n| `%s` | `%s` | %s | ", ntfsmac_report_doctor_name((int)k), w,
				 ok ? "true" : "false");
			if (number)
				snprintf(row + strlen(row), sizeof row - strlen(row), "%ld ", v);
			if (strstr(doc, row) == NULL)
				fprintf(stderr, "docs/REASONS.md: no row that starts with \"%s\"\n", row + 1);
			CHECK(strstr(doc, row) != NULL);
		}
	}
	CHECK_EQ_INT(rows, 25);
	CHECK_EQ_INT(doc_rows(doc, cause), rows);
}

/* ---------------- 05 ---------------- */

static long long cli_mono_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/*
 * A listener at `p` that never accepts, with its queue filled by non-blocking connects until the
 * kernel refuses one (macOS: ECONNREFUSED; Linux: EAGAIN). The descriptors go to `fds`; returns how
 * many there are (the listener is fds[0]), or 0 when the queue could not be filled.
 */
static int full_listener(const char *p, int *fds, int cap)
{
	struct sockaddr_un sa;
	int n = 0, e = 0;

	memset(&sa, 0, sizeof sa);
	sa.sun_family = AF_UNIX;
	if (snprintf(sa.sun_path, sizeof sa.sun_path, "%s", p) >= (int)sizeof sa.sun_path) {
		fprintf(stderr, "socket path too long\n");
		exit(2);
	}
	fds[n] = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fds[n] < 0 || bind(fds[n], (struct sockaddr *)&sa, sizeof sa) != 0 || listen(fds[n], 1) != 0)
		return 0;
	n++;
	while (n < cap) {
		int fd = socket(AF_UNIX, SOCK_STREAM, 0);

		if (fd < 0)
			break;
		(void)fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
		if (connect(fd, (struct sockaddr *)&sa, sizeof sa) != 0 && errno != EINPROGRESS) {
			e = errno;
			close(fd);
			break;
		}
		fds[n++] = fd;
	}
	return e == ECONNREFUSED || e == EAGAIN ? n : 0;
}

static char dir[128], path[160];

static void test_end_to_end(void)
{
	fake_sys_state s;
	ntfsmac_ctl_sys sys;
	ntfsmac_ctl_replay replay;
	ntfsmac_ctl_env env;
	fake_ops_state o;
	ntfsmac_ctl_ops ops = fake_ops();
	ntfsmac_ctl *ctl = NULL;
	const char *t = getenv("TMPDIR");
	char *argv[8];
	cap c;
	int rc;

	snprintf(dir, sizeof dir, "%s%sntfsmac-cli-XXXXXX", t != NULL ? t : "/tmp",
		 (t != NULL && t[strlen(t) - 1] == '/') ? "" : "/");
	CHECK(mkdtemp(dir) != NULL);
	snprintf(path, sizeof path, "%s/s", dir);

	fake_sys_init(&s, &sys);
	ntfsmac_ctl_replay_init(&replay);
	memset(&env, 0, sizeof env);
	env.sys = &sys;
	env.replay = &replay;
	memset(&o, 0, sizeof o);
	o.status = NTFSMAC_DMN_OK;
	CHECK_EQ_INT(ntfsmac_ctl_start_env(path, &ops, &o, &env, &ctl), NTFSMAC_DMN_OK);

#define RUN(...)                                                       \
	do {                                                           \
		const char *a_[] = {"ntfsmac", "--socket", path, __VA_ARGS__}; \
		size_t n_ = sizeof a_ / sizeof a_[0], k_;              \
		for (k_ = 0; k_ < n_; k_++)                            \
			argv[k_] = (char *)a_[k_];                     \
		cap_open(&c);                                          \
		rc = ntfsmac_cli_main((int)n_, argv, c.ctx.out, c.ctx.err); \
		cap_close(&c);                                         \
	} while (0)

	o.reply = "{\"ok\":true,\"volumes\":[{\"bsd\":\"disk4s1\",\"label\":\"Photos\",\"state\":\"Mounted\","
		  "\"mount\":\"rw\",\"mountpoint\":\"/Volumes/Photos\",\"reason\":\"\"}]}";
	RUN("list");
	CHECK_EQ_INT(rc, 0);
	CHECK(strstr(c.out, "Photos") != NULL);
	CHECK_EQ_INT(o.calls[NTFSMAC_CTL_CMD_LIST], 1);
	cap_free(&c);

	o.reply = "{\"ok\":true,\"result\":\"mounted\",\"mode\":\"ro\"}";
	RUN("mount", "--ro", "disk4s1");
	CHECK_EQ_INT(rc, 0);
	CHECK(o.read_only && strcmp(o.bsd, "disk4s1") == 0);
	CHECK(strstr(c.out, "mode: ro") != NULL);
	cap_free(&c);
	RUN("mount", "disk4s1");
	CHECK_EQ_INT(rc, 0);
	CHECK(!o.read_only);
	cap_free(&c);

	/*
	 * T-M7-37: a mount that ended Failed is a failed request: exit 1, the reason and the volume
	 * on stderr, nothing on stdout; one still in progress ("started") exits 0
	 */
	o.reply = "{\"ok\":false,\"error\":\"failed\",\"reason\":\"hibernated\",\"volume\":{\"bsd\":\"disk4s1\","
		  "\"label\":\"Photos\",\"state\":\"Failed\",\"mount\":\"none\",\"mountpoint\":\"\","
		  "\"reason\":\"hibernated\"}}";
	o.status = NTFSMAC_DMN_E_STATE;
	RUN("mount", "disk4s1");
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_FAILED);
	CHECK_EQ_INT(c.outlen, 0);
	CHECK(strstr(c.err, "ntfsmac: Windows hibernation or fast startup is on; boot Windows, run powercfg /h "
			    "off, shut down fully. (reason: hibernated)\n") != NULL); /* T-M7-77 */
	CHECK(strstr(c.err, "\nvolume:\n  bsd: disk4s1\n") != NULL);
	CHECK(strstr(c.err, "  state: Failed\n") != NULL);
	CHECK(strstr(c.err, "  reason:") == NULL); /* the reason is in the first line, once */
	cap_free(&c);
	/* a volume reason other than the reply's is still shown */
	o.reply = "{\"ok\":false,\"error\":\"failed\",\"volume\":{\"bsd\":\"disk4s1\",\"state\":\"Failed\","
		  "\"reason\":\"spawn\"}}";
	RUN("mount", "disk4s1");
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_FAILED);
	CHECK(strstr(c.err, "  reason: spawn: The file system program was not started, or it did not "
			    "give a working mount.\n") != NULL);
	cap_free(&c);
	/* a reason with a text of its own keeps it (T-M7-23: nobody at the console) */
	o.reply = "{\"ok\":false,\"error\":\"failed\",\"reason\":\"no_console_user\",\"volume\":{\"bsd\":\"disk4s1\","
		  "\"state\":\"Failed\",\"reason\":\"no_console_user\"}}";
	RUN("mount", "disk4s1");
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_FAILED);
	CHECK_EQ_INT(c.outlen, 0);
	{
		static const char head[] = "ntfsmac: Nobody is logged in at the console, so the volume was not "
					   "mounted now; it is attached when a user logs in. (reason: no_console_user)\n"
					   "volume:\n";

		CHECK(strncmp(c.err, head, sizeof head - 1) == 0);
	}
	CHECK(strstr(c.err, "No user is logged in") == NULL && strstr(c.err, "request failed") == NULL);
	CHECK(strstr(c.err, "  reason:") == NULL); /* the token once, in the first line */
	CHECK(strstr(c.err, "  state: Failed\n") != NULL);
	cap_free(&c);
	o.status = NTFSMAC_DMN_OK;
	o.reply = "{\"ok\":true,\"result\":\"started\",\"volume\":{\"bsd\":\"disk4s1\",\"state\":\"Probing\"}}";
	RUN("mount", "disk4s1");
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_OK);
	CHECK(strstr(c.out, "result: started\n") != NULL && strstr(c.out, "  state: Probing\n") != NULL);
	CHECK_EQ_INT(c.errlen, 0);
	cap_free(&c);
	o.reply = "{\"ok\":true,\"result\":\"mounted\",\"mode\":\"ro\"}";

	RUN("unmount", "--force", "disk4s1");
	CHECK_EQ_INT(rc, 0);
	CHECK(o.force);
	cap_free(&c);
	RUN("unmount", "disk4s1");
	CHECK(!o.force);
	cap_free(&c);

	RUN("status", "disk4s1");
	CHECK_EQ_INT(rc, 0);
	CHECK_EQ_INT(o.calls[NTFSMAC_CTL_CMD_STATUS], 1);
	cap_free(&c);
	/* `doctor` looks at this Mac too, so it is run with stand-ins: U-CTL-SET-04 in ctl_setup.c */

	/* a peer that fails the gate is closed without a reply: exit 3 and text */
	s.socket_peer.console_user = false;
	s.socket_peer.admin = false;
	RUN("list");
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_UNAVAILABLE);
	CHECK(strstr(c.err, "ntfsmac:") != NULL);
	/* the text names both causes: a busy daemon drops an allowed client the same way */
	CHECK(strstr(c.err, "closed the connection without a reply") != NULL);
	CHECK(strstr(c.err, "busy") != NULL && strstr(c.err, "administrator") != NULL);
	CHECK_EQ_INT(o.calls[NTFSMAC_CTL_CMD_LIST], 1); /* only the call made before */
	cap_free(&c);
	s.socket_peer = good_peer();

	/*
	 * The CLI refuses a bad BSD name itself (U-CTL-CLI-13); the daemon refuses one that another
	 * client sends, and does not hand it on
	 */
	{
		static const char *const line[] = {
			"{\"cmd\":\"status\",\"bsd\":\"../../etc\"}",
			"{\"cmd\":\"mount\",\"bsd\":\"disk4s\"}",
			"{\"cmd\":\"unmount\",\"bsd\":\"/dev/disk4\"}",
			"{\"cmd\":\"status\",\"bsd\":\"disk1234567\"}",
		};
		char reply[256], why[256];
		int before = fake_total_calls(&o);
		size_t k;

		for (k = 0; k < sizeof line / sizeof line[0]; k++) {
			CHECK_EQ_INT(ntfsmac_cli_exchange(path, line[k], 5000, reply, sizeof reply, why,
							  sizeof why), 0);
			CHECK(strcmp(reply, "{\"ok\":false,\"error\":\"bad_field\"}") == 0);
		}
		CHECK_EQ_INT(fake_total_calls(&o), before);
	}

	/*
	 * journal-clear and repair refuse --socket (L5): a usage error before
	 * anything is asked or sent, so no authorization form can reach another
	 * socket. Without --socket they go to the XPC service (test_privileged).
	 */
	RUN("journal-clear", "disk4s1");
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_USAGE);
	CHECK(strstr(c.err, "--socket") != NULL);
	cap_free(&c);
	RUN("repair", "--clear-dirty", "disk4s1");
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_USAGE);
	CHECK(strstr(c.err, "--socket") != NULL);
	cap_free(&c);
	RUN("repair", "--sync-mirror", "disk4s1");
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_USAGE);
	cap_free(&c);
	CHECK_EQ_INT(o.calls[NTFSMAC_CTL_CMD_JOURNAL_CLEAR] + o.calls[NTFSMAC_CTL_CMD_REPAIR], 0);

	/* usage errors */
	RUN();
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_USAGE);
	cap_free(&c);
	RUN("frobnicate");
	CHECK_EQ_INT(rc, 2);
	cap_free(&c);
	RUN("list", "extra");
	CHECK_EQ_INT(rc, 2);
	cap_free(&c);
	RUN("status");
	CHECK_EQ_INT(rc, 2);
	cap_free(&c);
	RUN("status", "/dev/disk4");
	CHECK_EQ_INT(rc, 2);
	cap_free(&c);
	RUN("mount");
	CHECK_EQ_INT(rc, 2);
	cap_free(&c);
	RUN("mount", "--force", "disk4");
	CHECK_EQ_INT(rc, 2);
	cap_free(&c);
	RUN("mount", "--ro", "--ro", "disk4");
	CHECK_EQ_INT(rc, 2);
	cap_free(&c);
	RUN("unmount", "disk4", "disk5");
	CHECK_EQ_INT(rc, 2);
	cap_free(&c);
	/* there is no command `version`, only the option (test_version) */
	RUN("version");
	CHECK_EQ_INT(rc, 2);
	cap_free(&c);
	RUN("help");
	CHECK_EQ_INT(rc, 0);
	CHECK(strstr(c.out, "usage:") != NULL);
	cap_free(&c);
	{
		char *a2[] = {"ntfsmac", "--socket"};

		cap_open(&c);
		rc = ntfsmac_cli_main(2, a2, c.ctx.out, c.ctx.err);
		cap_close(&c);
		CHECK_EQ_INT(rc, 2);
		cap_free(&c);
	}

	ntfsmac_ctl_stop(ctl);

	/* no daemon: no file at the path, the old text at once (no retry) */
	{
		long long t0 = cli_mono_ms();

		RUN("list");
		CHECK(cli_mono_ms() - t0 < 1000);
	}
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_UNAVAILABLE);
	CHECK(strstr(c.err, "not running") != NULL);
	CHECK(strstr(c.err, "busy") == NULL);
	cap_free(&c);

	/* a busy daemon (T-M7-34): a socket file whose queue is full; retried for 2 s, then the new text */
	{
		int fds[256], n, k;
		long long t0, dt;

		n = full_listener(path, fds, (int)(sizeof fds / sizeof fds[0]));
		CHECK(n > 1);
		t0 = cli_mono_ms();
		RUN("list");
		dt = cli_mono_ms() - t0;
		CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_UNAVAILABLE);
		CHECK(strstr(c.err, "busy or not running") != NULL);
		CHECK(dt >= 1800 && dt < 6000);
		cap_free(&c);
		for (k = 0; k < n; k++)
			close(fds[k]);
		unlink(path);
	}

	rmdir(dir);
}

/* ---------------- 07 ---------------- */

/*
 * U-CTL-CLI-07 (T-M7-36): the CLI checks the uid of the server before it sends a byte. Against the
 * real server with fake operations: the test's own uid works, another uid fails with the new text
 * and reaches no operation. Against a bare listener: the connection it accepts afterwards carries
 * no byte at all.
 */
static void test_server_uid(void)
{
	fake_sys_state s;
	ntfsmac_ctl_sys sys;
	ntfsmac_ctl_replay replay;
	ntfsmac_ctl_env env;
	fake_ops_state o;
	ntfsmac_ctl_ops ops = fake_ops();
	ntfsmac_ctl *ctl = NULL;
	const char *t = getenv("TMPDIR");
	char reply[512], why[160];
	long me = (long)getuid(), other = (long)getuid() + 1;

	snprintf(dir, sizeof dir, "%s%sntfsmac-cli-XXXXXX", t != NULL ? t : "/tmp",
		 (t != NULL && t[strlen(t) - 1] == '/') ? "" : "/");
	CHECK(mkdtemp(dir) != NULL);
	snprintf(path, sizeof path, "%s/s", dir);

	fake_sys_init(&s, &sys);
	ntfsmac_ctl_replay_init(&replay);
	memset(&env, 0, sizeof env);
	env.sys = &sys;
	env.replay = &replay;
	memset(&o, 0, sizeof o);
	o.status = NTFSMAC_DMN_OK;
	o.reply = "{\"ok\":true,\"volumes\":[]}";
	CHECK_EQ_INT(ntfsmac_ctl_start_env(path, &ops, &o, &env, &ctl), NTFSMAC_DMN_OK);

	fake_sync();
	CHECK_EQ_INT(ntfsmac_cli_exchange_uid(path, me, "{\"cmd\":\"list\"}", 3000, reply, sizeof reply,
					      why, sizeof why), 0);
	CHECK(strncmp(reply, "{\"ok\":true", 10) == 0);
	CHECK_EQ_INT(ntfsmac_cli_exchange_uid(path, other, "{\"cmd\":\"list\"}", 3000, reply,
					      sizeof reply, why, sizeof why), -1);
	CHECK(strstr(why, "not the ntfsmac daemon's") != NULL);
	/* a path given with --socket is not checked (NTFSMAC_CLI_SERVER_ANY) */
	CHECK_EQ_INT(ntfsmac_cli_exchange(path, "{\"cmd\":\"list\"}", 3000, reply, sizeof reply, why,
					  sizeof why), 0);
	ntfsmac_ctl_stop(ctl);
	fake_sync();
	CHECK_EQ_INT(o.calls[NTFSMAC_CTL_CMD_LIST], 2); /* the refused exchange reached nothing */

	/* a bare listener: the refused exchange sent no byte */
	{
		struct sockaddr_un sa;
		int l = socket(AF_UNIX, SOCK_STREAM, 0), a;
		char b[16];

		memset(&sa, 0, sizeof sa);
		sa.sun_family = AF_UNIX;
		CHECK(snprintf(sa.sun_path, sizeof sa.sun_path, "%s", path) < (int)sizeof sa.sun_path);
		CHECK(l >= 0 && bind(l, (struct sockaddr *)&sa, sizeof sa) == 0 && listen(l, 4) == 0);
		CHECK_EQ_INT(ntfsmac_cli_exchange_uid(path, other, "{\"cmd\":\"list\"}", 3000, reply,
						      sizeof reply, why, sizeof why), -1);
		CHECK(strstr(why, "not the ntfsmac daemon's") != NULL);
		(void)fcntl(l, F_SETFL, fcntl(l, F_GETFL) | O_NONBLOCK);
		a = accept(l, NULL, NULL);
		CHECK(a >= 0);
		if (a >= 0) {
			CHECK_EQ_INT(recv(a, b, sizeof b, 0), 0); /* end of stream, no request byte */
			close(a);
		}
		close(l);
		unlink(path);
	}
	rmdir(dir);
}

/* ---------------- 17 ---------------- */

typedef struct early_close {
	int listener;
	const char *reply; /* NULL: close without a word */
} early_close;

static void *early_close_main(void *arg)
{
	const early_close *e = arg;
	struct pollfd p = {.fd = e->listener, .events = POLLIN, .revents = 0};
	int fd = poll(&p, 1, 10000) > 0 ? accept(e->listener, NULL, NULL) : -1; /* no wait for ever without a client */

	if (fd >= 0) {
		if (e->reply != NULL)
			(void)send(fd, e->reply, strlen(e->reply), 0);
		close(fd); /* nothing of the request was read */
	}
	return NULL;
}

/*
 * U-CTL-CLI-17 (T-M7-181): the daemon closes the connection before it has the whole request. The request
 * is far longer than the buffers of a socket, so the CLI is always still sending at that time. Without a
 * reply: the text that names both causes, as for a close after the request; with one: the reply.
 */
static void test_early_close(void)
{
	enum { LONG_LINE = 8 * 1024 * 1024 };
	static const char said[] = "{\"ok\":false,\"error\":\"bad_request\"}";
	static const char said_line[] = "{\"ok\":false,\"error\":\"bad_request\"}\n";
	const char *t = getenv("TMPDIR");
	struct sockaddr_un sa;
	char *line = malloc(LONG_LINE + 1);
	int l, i;

	REQUIRE(line != NULL);
	memset(line, 'x', LONG_LINE);
	line[LONG_LINE] = '\0';
	snprintf(dir, sizeof dir, "%s%sntfsmac-cli-XXXXXX", t != NULL ? t : "/tmp",
		 (t != NULL && t[strlen(t) - 1] == '/') ? "" : "/");
	REQUIRE(mkdtemp(dir) != NULL);
	snprintf(path, sizeof path, "%s/s", dir);
	memset(&sa, 0, sizeof sa);
	sa.sun_family = AF_UNIX;
	REQUIRE(snprintf(sa.sun_path, sizeof sa.sun_path, "%s", path) < (int)sizeof sa.sun_path);
	l = socket(AF_UNIX, SOCK_STREAM, 0);
	REQUIRE(l >= 0 && bind(l, (struct sockaddr *)&sa, sizeof sa) == 0 && listen(l, 4) == 0);

	for (i = 0; i < 2; i++) {
		early_close e = {.listener = l, .reply = i == 0 ? NULL : said_line};
		char reply[512] = "", why[256] = "";
		pthread_t th;
		int rc;

		REQUIRE(pthread_create(&th, NULL, early_close_main, &e) == 0);
		rc = ntfsmac_cli_exchange(path, line, 10000, reply, sizeof reply, why, sizeof why);
		pthread_join(th, NULL);
		if (i == 0) {
			CHECK_EQ_INT(rc, -1);
			CHECK(strstr(why, "closed the connection without a reply") != NULL);
		} else {
			CHECK_EQ_INT(rc, 0);
			CHECK(strcmp(reply, said) == 0);
		}
		if (rc != 0)
			fprintf(stderr, "early close, case %d: %s\n", i, why);
	}
	close(l);
	unlink(path);
	rmdir(dir);
	free(line);
}

/* ---------------- 06 ---------------- */

typedef struct priv_fake {
	int acquire_calls, release_calls, xchg_calls;
	int acquire_rc;
	char acquire_err[64];
	char prompt[256];
	char service[128];
	char line[NTFSMAC_CTL_LINE_MAX + 1];
	const char *reply;
	int xchg_rc;
	int root;
	int root_only; /* the daemon accepts only a root caller (the product, after U17) */
	int xchg_at_release; /* order check: the form is freed only after the exchange */
} priv_fake;

static priv_fake g_pf;

static int pf_acquire(const char *prompt, char hex[2 * NTFSMAC_CTL_AUTH_FORM_BYTES + 1],
		      ntfsmac_cli_authz **out, char *err_text, size_t err_cap)
{
	g_pf.acquire_calls++;
	snprintf(g_pf.prompt, sizeof g_pf.prompt, "%s", prompt);
	*out = NULL;
	if (g_pf.acquire_rc != 0) {
		snprintf(err_text, err_cap, "%s", g_pf.acquire_err);
		return -1;
	}
	memset(hex, 'a', 2 * NTFSMAC_CTL_AUTH_FORM_BYTES);
	hex[2 * NTFSMAC_CTL_AUTH_FORM_BYTES] = '\0';
	*out = (ntfsmac_cli_authz *)&g_pf;
	return 0;
}

static void pf_release(ntfsmac_cli_authz *h)
{
	CHECK(h == (ntfsmac_cli_authz *)&g_pf);
	g_pf.release_calls++;
	g_pf.xchg_at_release = g_pf.xchg_calls;
}

static int pf_xchg(const char *service, const char *line, int timeout_ms, char *reply, size_t cap,
		   char *err_text, size_t err_cap)
{
	(void)timeout_ms;
	g_pf.xchg_calls++;
	snprintf(g_pf.service, sizeof g_pf.service, "%s", service);
	snprintf(g_pf.line, sizeof g_pf.line, "%s", line);
	if (g_pf.xchg_rc != 0) {
		snprintf(err_text, err_cap, "the ntfsmac daemon is not running");
		return -1;
	}
	snprintf(reply, cap, "%s", g_pf.reply);
	return 0;
}

static const char *g_status_reply;
static int g_status_calls, g_status_timeout;

static int pf_sock(const char *path, const char *line, int timeout_ms, char *reply, size_t cap,
		   char *err_text, size_t err_cap)
{
	(void)path;
	(void)err_cap;
	g_status_calls++;
	g_status_timeout = timeout_ms;
	CHECK(strstr(line, "\"cmd\":\"status\"") != NULL);
	if (g_status_reply == NULL) {
		snprintf(err_text, err_cap, "no daemon");
		return -1;
	}
	snprintf(reply, cap, "%s", g_status_reply);
	return 0;
}

static int pf_is_root(void)
{
	return g_pf.root;
}

static int pf_root_only(void)
{
	return g_pf.root_only;
}

static void slow_fn(void *arg)
{
	(void)arg;
	usleep(1500 * 1000);
}

static void quick_fn(void *arg)
{
	*(int *)arg = 7;
}

static const char *const priv_ok_reply = "{\"ok\":true,\"result\":\"cleared\",\"warning\":\"none\"}";

/* Run `ntfsmac journal-clear --label L --serial 12345678 disk4s1` against the fake state in g_pf. */
static int run_jc(cap *c, const ntfsmac_cli_priv_hooks *hk)
{
	char *a[] = {"ntfsmac", "journal-clear", "--label", "L", "--serial", "12345678", "disk4s1"};
	int rc;

	cap_open(c);
	rc = ntfsmac_cli_main_hooks(7, a, c->ctx.out, c->ctx.err, hk);
	cap_close(c);
	return rc;
}

static void pf_reset(const char *reply)
{
	g_status_calls = 0;
	memset(&g_pf, 0, sizeof g_pf);
	g_pf.reply = reply;
}

static int run_priv_reply(cap *c, ntfsmac_cli_priv_hooks *hk, FILE *in, int argc, char **argv,
			  const char *reply)
{
	int rc;

	pf_reset(reply);
	hk->in = in;
	cap_open(c);
	rc = ntfsmac_cli_main_hooks(argc, argv, c->ctx.out, c->ctx.err, hk);
	cap_close(c);
	return rc;
}

static int run_priv(cap *c, ntfsmac_cli_priv_hooks *hk, FILE *in, int argc, char **argv)
{
	return run_priv_reply(c, hk, in, argc, argv, priv_ok_reply);
}

static void test_privileged(void)
{
	ntfsmac_cli_priv_hooks hk = {pf_acquire, pf_release, pf_xchg, pf_is_root, pf_sock, NULL,
				     pf_root_only, NULL, NULL, NULL};
	cap c;
	int rc;
	FILE *in;

	/* options given: the dialog line, one prompt, the request on the XPC service with the form */
	{
		char *a[] = {"ntfsmac", "journal-clear", "--label", "My Disk", "--serial", "1a2b3c4d", "disk4s1"};

		rc = run_priv(&c, &hk, NULL, 7, a);
	}
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_OK);
	CHECK(strstr(c.err, "password") != NULL && strstr(c.err, "dialog") != NULL);
	CHECK(strstr(c.err, "seconds") != NULL); /* the prompt has its own limit */
	CHECK_EQ_INT(g_pf.acquire_calls, 1);
	CHECK_EQ_INT(g_pf.xchg_calls, 1);
	CHECK(strcmp(g_pf.service, NTFSMAC_CTL_XPC_SERVICE) == 0);
	CHECK(strstr(g_pf.line, "\"cmd\":\"journal_clear\"") != NULL);
	CHECK(strstr(g_pf.line, "\"bsd\":\"disk4s1\"") != NULL);
	CHECK(strstr(g_pf.line, "\"confirm_label\":\"My Disk\"") != NULL);
	CHECK(strstr(g_pf.line, "\"confirm_serial\":\"1A2B3C4D\"") != NULL); /* upper-cased */
	CHECK(strstr(g_pf.line, "\"auth\":\"aaaaaaaa") != NULL);
	CHECK_EQ_INT(g_pf.release_calls, 1);
	CHECK_EQ_INT(g_pf.xchg_at_release, 1); /* freed after the exchange, not before */
	CHECK(strstr(c.out, "cleared") != NULL);
	CHECK(strstr(c.err, "does not check or repair") != NULL); /* what it does and does not do */
	cap_free(&c);

	/* U-CTL-WIRE-03 (T-M7-105): the three requests byte for byte, with a form and as root */
	{
		static char form[2 * NTFSMAC_CTL_AUTH_FORM_BYTES + 1];
		static const struct {
			const char *cmd, *flag, *head;
		} k[] = {
			{"journal-clear", NULL, "{\"cmd\":\"journal_clear\",\"bsd\":\"disk4s1\","},
			{"repair", "--clear-dirty", "{\"cmd\":\"repair\",\"bsd\":\"disk4s1\",\"action\":\"clear_dirty\","},
			{"repair", "--sync-mirror", "{\"cmd\":\"repair\",\"bsd\":\"disk4s1\",\"action\":\"sync_mirror\","},
		};
		size_t i;
		int root;

		memset(form, 'a', sizeof form - 1);
		for (i = 0; i < sizeof k / sizeof k[0]; i++)
			for (root = 0; root < 2; root++) {
				char *a[9], want[300];
				int n = 0;

				a[n++] = "ntfsmac";
				a[n++] = (char *)(uintptr_t)k[i].cmd;
				if (k[i].flag != NULL)
					a[n++] = (char *)(uintptr_t)k[i].flag;
				a[n++] = "--label";
				a[n++] = "My Disk";
				a[n++] = "--serial";
				a[n++] = "1a2b3c4d";
				a[n++] = "disk4s1";
				pf_reset(priv_ok_reply);
				g_pf.root = root;
				cap_open(&c);
				rc = ntfsmac_cli_main_hooks(n, a, c.ctx.out, c.ctx.err, &hk);
				cap_close(&c);
				CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_OK);
				snprintf(want, sizeof want, "%s\"confirm_label\":\"My Disk\",\"confirm_serial\":\"1A2B3C4D\"%s%s%s}",
					 k[i].head, root ? "" : ",\"auth\":\"", root ? "" : form, root ? "" : "\"");
				if (strcmp(g_pf.line, want) != 0)
					fprintf(stderr, "request: %s\n   want: %s\n", g_pf.line, want);
				CHECK(strcmp(g_pf.line, want) == 0);
				cap_free(&c);
			}
	}

	/* the typed confirmation, from the terminal */
	in = tmpfile();
	CHECK(in != NULL);
	fputs("Photos\n0000beef\n", in);
	rewind(in);
	{
		char *a[] = {"ntfsmac", "journal-clear", "disk4s1"};

		rc = run_priv(&c, &hk, in, 3, a);
	}
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_OK);
	CHECK(strstr(g_pf.line, "\"confirm_label\":\"Photos\"") != NULL);
	CHECK(strstr(g_pf.line, "\"confirm_serial\":\"0000BEEF\"") != NULL);
	cap_free(&c);
	fclose(in);

	/* nothing typed: nothing sent, no dialog */
	in = tmpfile();
	{
		char *a[] = {"ntfsmac", "journal-clear", "disk4s1"};

		rc = run_priv(&c, &hk, in, 3, a);
	}
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_USAGE);
	CHECK_EQ_INT(g_pf.acquire_calls + g_pf.xchg_calls, 0);
	cap_free(&c);
	fclose(in);

	/* a serial of the wrong shape, a label that is too long, bad names and options */
	{
		char big[400];
		char *a1[] = {"ntfsmac", "journal-clear", "--label", "L", "--serial", "12345", "disk4s1"};
		char *a2[] = {"ntfsmac", "journal-clear", "--label", "L", "--serial", "1234567G", "disk4s1"};
		char *a3[] = {"ntfsmac", "journal-clear", "--label", big, "--serial", "12345678", "disk4s1"};
		char *a4[] = {"ntfsmac", "journal-clear", "--label", "L", "--serial", "12345678", "/dev/disk4s1"};
		char *a5[] = {"ntfsmac", "journal-clear", "--label", "L", "--serial", "12345678", "disk4"};
		char *a6[] = {"ntfsmac", "journal-clear", "--label", "L", "--serial", "12345678", "disk4s1", "disk5s1"};
		char *a7[] = {"ntfsmac", "journal-clear", "--force", "disk4s1"};
		char *a8[] = {"ntfsmac", "journal-clear", "--label", "L", "--label", "M", "--serial", "12345678", "disk4s1"};
		char *a9[] = {"ntfsmac", "journal-clear", "--label", "L", "--serial", "12345678", "diskX"};

		memset(big, 'x', sizeof big);
		big[sizeof big - 1] = '\0';
		rc = run_priv(&c, &hk, NULL, 7, a1);
		CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_USAGE);
		CHECK_EQ_INT(g_pf.acquire_calls + g_pf.xchg_calls, 0);
		cap_free(&c);
		rc = run_priv(&c, &hk, NULL, 7, a2);
		CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_USAGE);
		cap_free(&c);
		rc = run_priv(&c, &hk, NULL, 7, a3);
		CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_USAGE);
		CHECK_EQ_INT(g_pf.acquire_calls + g_pf.xchg_calls, 0);
		cap_free(&c);
		rc = run_priv(&c, &hk, NULL, 7, a4);
		CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_USAGE);
		cap_free(&c);
		rc = run_priv(&c, &hk, NULL, 7, a5);
		CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_OK); /* a whole disk name has the shape; the daemon decides */
		cap_free(&c);
		rc = run_priv(&c, &hk, NULL, 8, a6);
		CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_USAGE);
		cap_free(&c);
		rc = run_priv(&c, &hk, NULL, 4, a7);
		CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_USAGE);
		cap_free(&c);
		rc = run_priv(&c, &hk, NULL, 9, a8);
		CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_USAGE);
		cap_free(&c);
		rc = run_priv(&c, &hk, NULL, 7, a9);
		CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_USAGE);
		cap_free(&c);
	}

	/* the dialog fails or times out: nothing sent */
	pf_reset(priv_ok_reply);
	g_pf.acquire_rc = -1;
	snprintf(g_pf.acquire_err, sizeof g_pf.acquire_err, "no answer to the administrator prompt");
	rc = run_jc(&c, &hk);
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_FAILED);
	CHECK(strstr(c.err, "no answer") != NULL);
	CHECK_EQ_INT(g_pf.xchg_calls, 0);
	CHECK_EQ_INT(g_pf.release_calls, 0);
	cap_free(&c);

	/* root: no dialog, no form in the request, said so */
	pf_reset(priv_ok_reply);
	g_pf.root = 1;
	rc = run_jc(&c, &hk);
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_OK);
	CHECK_EQ_INT(g_pf.acquire_calls, 0);
	CHECK(strstr(g_pf.line, "\"auth\"") == NULL);
	CHECK(strstr(c.err, "root") != NULL);
	CHECK_EQ_INT(g_pf.release_calls, 0);
	cap_free(&c);

	/* root-only daemon (the product after U17), caller not root: told to use sudo before
	 * anything is typed; no dialog, no request */
	pf_reset(priv_ok_reply);
	g_pf.root_only = 1;
	rc = run_jc(&c, &hk);
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_FAILED);
	CHECK(strstr(c.err, "sudo ntfsmac journal-clear disk4s1") != NULL);
	CHECK(strstr(c.err, "Type the volume label") == NULL);
	CHECK_EQ_INT(g_pf.acquire_calls, 0);
	CHECK_EQ_INT(g_pf.xchg_calls, 0);
	cap_free(&c);
	{
		char *a[] = {"ntfsmac", "repair", "--clear-dirty", "disk4s1"};

		pf_reset(priv_ok_reply);
		g_pf.root_only = 1;
		cap_open(&c);
		rc = ntfsmac_cli_main_hooks(4, a, c.ctx.out, c.ctx.err, &hk);
		cap_close(&c);
	}
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_FAILED);
	CHECK(strstr(c.err, "sudo ntfsmac repair --clear-dirty disk4s1") != NULL);
	CHECK_EQ_INT(g_pf.xchg_calls, 0);
	cap_free(&c);

	/* root-only daemon, root caller: no dialog, no form, the request goes out */
	pf_reset(priv_ok_reply);
	g_pf.root_only = 1;
	g_pf.root = 1;
	rc = run_jc(&c, &hk);
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_OK);
	CHECK_EQ_INT(g_pf.acquire_calls, 0);
	CHECK_EQ_INT(g_pf.xchg_calls, 1);
	CHECK(strstr(g_pf.line, "\"auth\"") == NULL);
	CHECK(strstr(c.err, "may refuse") == NULL);
	cap_free(&c);

	/* the build's choice matches the CMake option */
#if defined(NTFSMAC_CTL_AUTHZ_FALLBACK_ROOT) && NTFSMAC_CTL_AUTHZ_FALLBACK_ROOT
	CHECK_EQ_INT(ntfsmac_cli_root_only(), 1);
#else
	CHECK_EQ_INT(ntfsmac_cli_root_only(), 0);
#endif

	/* the daemon refuses: text from the table, exit code 1, the form still freed */
	pf_reset("{\"ok\":false,\"error\":\"denied\",\"reason\":\"probe_not_clean\"}");
	rc = run_jc(&c, &hk);
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_FAILED);
	CHECK(strstr(c.err, "not clean") != NULL);
	CHECK_EQ_INT(g_pf.release_calls, 1);
	cap_free(&c);
	pf_reset("{\"ok\":false,\"error\":\"denied\",\"reason\":\"wrong_channel\"}");
	rc = run_jc(&c, &hk);
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_FAILED);
	CHECK(strstr(c.err, "not served on this connection") != NULL);
	cap_free(&c);

	/* no service: unavailable, form freed */
	pf_reset(NULL);
	g_pf.xchg_rc = -1;
	rc = run_jc(&c, &hk);
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_UNAVAILABLE);
	CHECK(strstr(c.err, "not running") != NULL);
	CHECK_EQ_INT(g_pf.release_calls, 1);
	cap_free(&c);

	/* the stronger words of section 3.5 reach the user after the reply */
	pf_reset("{\"ok\":true,\"result\":\"cleared\",\"warning\":\"write_error\"}");
	rc = run_jc(&c, &hk);
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_OK);
	CHECK(strstr(c.err, "write error") != NULL);
	cap_free(&c);
	pf_reset("{\"ok\":true,\"result\":\"cleared\",\"warning\":\"lost_flush\"}");
	rc = run_jc(&c, &hk);
	CHECK(strstr(c.err, "nothing shows that this volume was checked") != NULL);
	cap_free(&c);
	/* T-M7-105: only the member `warning` of the reply counts, however the reply is written */
	pf_reset("{ \"ok\": true, \"result\": \"cleared\", \"warning\": \"write_error\" }");
	rc = run_jc(&c, &hk);
	CHECK(strstr(c.err, ntfsmac_cli_warning_text(NTFSMAC_CTL_WARNING_WRITE_ERROR)) != NULL);
	cap_free(&c);
	pf_reset("{\"ok\":true,\"result\":\"cleared\",\"warning\":\"none\",\"journal\":{\"warning\":\"write_error\"}}");
	rc = run_jc(&c, &hk);
	CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_OK);
	CHECK(strstr(c.err, "Warning:") == NULL);
	cap_free(&c);

	/* repair --clear-dirty and --sync-mirror: the repair request with the action */
	{
		char *a1[] = {"ntfsmac", "repair", "--clear-dirty", "--label", "L", "--serial", "12345678", "disk4s1"};
		char *a2[] = {"ntfsmac", "repair", "--sync-mirror", "--label", "L", "--serial", "12345678", "disk4s1"};
		char *a3[] = {"ntfsmac", "repair", "disk4s1"};
		char *a4[] = {"ntfsmac", "repair"};

		rc = run_priv(&c, &hk, NULL, 8, a1);
		CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_OK);
		CHECK(strstr(g_pf.line, "\"cmd\":\"repair\"") != NULL);
		CHECK(strstr(g_pf.line, "\"action\":\"clear_dirty\"") != NULL);
		CHECK(strstr(g_pf.line, "\"auth\":") != NULL);
		CHECK(strstr(c.err, "does not check or repair") != NULL);
		cap_free(&c);
		/* the reply of the daemon carries the fresh probe state */
		pf_reset("{\"ok\":true,\"result\":\"repaired\",\"state\":\"dirty_flag\",\"journal_entry\":\"untouched\"}");
		cap_open(&c);
		rc = ntfsmac_cli_main_hooks(8, a2, c.ctx.out, c.ctx.err, &hk);
		cap_close(&c);
		CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_OK);
		CHECK(strstr(g_pf.line, "\"cmd\":\"repair\"") != NULL);
		CHECK(strstr(g_pf.line, "\"action\":\"sync_mirror\"") != NULL);
		CHECK(strstr(g_pf.line, "\"confirm_serial\":\"12345678\"") != NULL);
		CHECK(strstr(c.err, "$MFTMirr") != NULL && strstr(c.err, "does not check or repair") != NULL);
		CHECK(strstr(c.err, "now shows: dirty_flag") != NULL);
		/* the journal is not part of this request: no entry facts */
		CHECK(strstr(c.err, "left the volume open") == NULL);
		cap_free(&c);
		/* not root in a root-only build: told to use sudo, before anything is typed */
		pf_reset(priv_ok_reply);
		g_pf.root_only = 1;
		cap_open(&c);
		rc = ntfsmac_cli_main_hooks(8, a2, c.ctx.out, c.ctx.err, &hk);
		cap_close(&c);
		CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_FAILED);
		CHECK(strstr(c.err, "sudo ntfsmac repair --sync-mirror disk4s1") != NULL);
		CHECK_EQ_INT(g_pf.acquire_calls + g_pf.xchg_calls, 0);
		cap_free(&c);
		rc = run_priv(&c, &hk, NULL, 3, a3);
		CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_USAGE);
		cap_free(&c);
		rc = run_priv(&c, &hk, NULL, 2, a4);
		CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_USAGE);
		cap_free(&c);
	}

	/*
	 * ADR-017: the specific warning is printed BEFORE the confirmation is read and before the
	 * dialog: the status reply's journal member says what is special about this entry.
	 */
	{
		char *a[] = {"ntfsmac", "journal-clear", "disk4s1"};
		char *warn;
		char *conf;

		g_status_reply = "{\"ok\":true,\"journal\":{\"marker\":\"set\",\"state\":\"write_error\","
				 "\"warning\":\"write_error\",\"left_open\":\"2026-11-16T09:30:00Z\"}}";
		in = tmpfile();
		fputs("L\n12345678\n", in);
		rewind(in);
		rc = run_priv(&c, &hk, in, 3, a);
		CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_OK);
		CHECK_EQ_INT(g_status_calls, 1);
		warn = strstr(c.err, ntfsmac_cli_warning_text(NTFSMAC_CTL_WARNING_WRITE_ERROR));
		conf = strstr(c.err, "Type the volume label");
		CHECK(strstr(c.err, "left the volume open on 2026-11-16T09:30:00Z") != NULL);
		CHECK(warn != NULL && conf != NULL && warn < conf); /* the warning comes first */
		CHECK(conf != NULL && strstr(c.err, "dialog") != NULL && conf < strstr(c.err, "dialog"));
		cap_free(&c);
		fclose(in);

		g_status_reply = "{\"ok\":true,\"journal\":{\"marker\":\"set\",\"state\":\"open\","
				 "\"warning\":\"lost_flush\",\"left_open\":\"2026-11-16T09:30:00Z\"}}";
		in = tmpfile();
		fputs("L\n12345678\n", in);
		rewind(in);
		rc = run_priv(&c, &hk, in, 3, a);
		CHECK(strstr(c.err, "nothing shows that this volume was checked") != NULL);
		CHECK(strstr(c.err, "nothing shows") < strstr(c.err, "Type the volume label"));
		cap_free(&c);
		fclose(in);

		/*
		 * U-CTL-CLI-14 (T-M7-103): an entry that the daemon could not read. The same place, a text of
		 * its own, and no date. The reply to journal-clear has the word for a write error, for an older
		 * ntfsmac: nobody knows that the session ended with one, so the user is not told so.
		 */
		for (int i = 0; i < 2; i++) {
			char *r[] = {"ntfsmac", "repair", "--clear-dirty", "disk4s1"};
			static const char *const reply[] = {
				"{\"ok\":true,\"result\":\"cleared\",\"warning\":\"write_error\"}",
				"{\"ok\":true,\"result\":\"repaired\",\"journal_entry\":\"removed\","
				"\"warning\":\"journal_entry\"}",
			};

			g_status_reply = "{\"ok\":true,\"journal\":{\"state\":\"unreadable\","
					 "\"warning\":\"unreadable\"}}";
			in = tmpfile();
			fputs("L\n12345678\n", in);
			rewind(in);
			rc = run_priv_reply(&c, &hk, in, i == 0 ? 3 : 4, i == 0 ? a : r, reply[i]);
			CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_OK);
			warn = strstr(c.err, "journal entry for this volume could not be read");
			conf = strstr(c.err, "Type the volume label");
			CHECK(warn != NULL && conf != NULL && warn < conf);
			CHECK(strstr(c.err, "left the volume open on") == NULL && strstr(c.err, "1970") == NULL);
			CHECK(strstr(c.err, "write error") == NULL && strstr(c.out, "write_error") == NULL);
			if (i == 0) {
				CHECK(strcmp(c.out, "result: cleared\nwarning: unreadable\n") == 0);
				CHECK(conf != NULL && strstr(conf, ntfsmac_cli_warning_text(
								       NTFSMAC_CTL_WARNING_UNREADABLE)) != NULL);
			} else {
				CHECK(strstr(c.out, "warning: journal_entry\n") != NULL);
			}
			cap_free(&c);
			fclose(in);
		}

		/* no entry, or no answer: nothing special is said, the request goes on */
		g_status_reply = "{\"ok\":true,\"volume\":{}}";
		in = tmpfile();
		fputs("L\n12345678\n", in);
		rewind(in);
		rc = run_priv(&c, &hk, in, 3, a);
		CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_OK);
		CHECK(strstr(c.err, "left the volume open on") == NULL);
		cap_free(&c);
		fclose(in);
		g_status_reply = NULL;
		in = tmpfile();
		fputs("L\n12345678\n", in);
		rewind(in);
		rc = run_priv(&c, &hk, in, 3, a);
		CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_OK);
		cap_free(&c);
		fclose(in);
	}

	/*
	 * T-M7-81: both repairs accept a volume whose name walk ran out of time, so the user is told
	 * that a part of it was not checked: in general by every repair, as a warning when the last
	 * verdict of the daemon has the code, and after the repair when the reply says so. All but the
	 * last come before the confirmation is asked for. All of them, and the text of the code, claim
	 * the same, in the same words (`limits`), and no more.
	 */
	{
		char *clear[] = {"ntfsmac", "repair", "--clear-dirty", "disk4s1"};
		char *sync[] = {"ntfsmac", "repair", "--sync-mirror", "disk4s1"};
		char *jclear[] = {"ntfsmac", "journal-clear", "disk4s1"};
		static const char limits[] = "Directories that were not listed yet were checked in their record "
					     "only; damage in the rest cannot be ruled out.";
		static const char general[] = "the repair is still made when no check that was made failed, now or "
					      "earlier since the disk was attached. ";
		static const char before[] = "Warning: the last check of the file names on this volume did not finish";
		static const char after[] = "Warning: the check of the file names did not finish in its time.";
		static const struct {
			const char *status, *reply;
			bool warn_before, warn_after;
		} k[] = {
			{ "{\"ok\":true,\"probe\":{\"reason_codes\":[\"FLAG_DIRTY\",\"NAMES_TIMED_OUT\"]}}",
			  "{\"ok\":true,\"result\":\"repaired\",\"state\":\"unknown\",\"name_check\":\"timed_out\"}",
			  true, true },
			/* the walk ran out of time only in the check that was made for the request */
			{ "{\"ok\":true,\"probe\":{\"reason_codes\":[\"FLAG_DIRTY\"]}}",
			  "{\"ok\":true,\"result\":\"repaired\",\"state\":\"clean\",\"name_check\":\"timed_out\"}",
			  false, true },
			{ "{\"ok\":true,\"probe\":{\"reason_codes\":[\"NAMES_TIMED_OUT\",\"MFTMIRR_STALE\"]}}",
			  "{\"ok\":true,\"result\":\"repaired\",\"state\":\"clean\"}", true, false },
			/* a refusal: nothing was repaired, so nothing is said about the repair */
			{ "{\"ok\":true,\"probe\":{\"reason_codes\":[\"FLAG_DIRTY\",\"CHECK_FAILED\"]}}",
			  "{\"ok\":false,\"error\":\"denied\",\"reason\":\"probe_not_dirty_flag\"}", false, false },
			/* the check for the request ran out of time before the damage that is known */
			{ "{\"ok\":true,\"probe\":{\"reason_codes\":[\"FLAG_DIRTY\",\"CHECK_FAILED\"]}}",
			  "{\"ok\":false,\"error\":\"denied\",\"reason\":\"earlier_finding\"}", false, false },
			{ "{\"ok\":true,\"probe\":[\"NAMES_TIMED_OUT\"]}",
			  "{\"ok\":true,\"result\":\"repaired\",\"state\":\"clean\"}", false, false },
			{ NULL, "{\"ok\":true,\"result\":\"repaired\",\"state\":\"clean\"}", false, false },
		};
		size_t i;
		int w;

		for (i = 0; i < sizeof k / sizeof k[0]; i++)
			for (w = 0; w < 2; w++) {
				const char *conf, *p;

				g_status_reply = k[i].status;
				in = tmpfile();
				fputs("L\n12345678\n", in);
				rewind(in);
				pf_reset(k[i].reply);
				hk.in = in;
				cap_open(&c);
				rc = ntfsmac_cli_main_hooks(4, w == 0 ? clear : sync, c.ctx.out, c.ctx.err, &hk);
				cap_close(&c);
				CHECK_EQ_INT(rc, strstr(k[i].reply, "\"ok\":true") != NULL ? NTFSMAC_CLI_EXIT_OK
											: NTFSMAC_CLI_EXIT_FAILED);
				CHECK_EQ_INT(g_status_calls, 1);
				conf = strstr(c.err, "Type the volume label");
				p = strstr(c.err, general);
				CHECK(conf != NULL && p != NULL && p < conf);
				CHECK(p != NULL && strncmp(p + strlen(general), limits, strlen(limits)) == 0);
				p = strstr(c.err, before);
				CHECK((p != NULL) == k[i].warn_before);
				CHECK(p == NULL || (p < conf && strstr(p, "No check that was made failed.") != NULL));
				p = p != NULL ? strstr(p, limits) : NULL;
				CHECK((p != NULL) == k[i].warn_before);
				CHECK(p == NULL || strncmp(p + strlen(limits), " Windows chkdsk", 15) == 0);
				p = strstr(c.err, after);
				CHECK((p != NULL) == k[i].warn_after);
				CHECK(p == NULL || p > conf);
				p = p != NULL ? strstr(p, limits) : NULL;
				CHECK((p != NULL) == k[i].warn_after);
				CHECK(p == NULL || strncmp(p + strlen(limits), " Run Windows chkdsk", 19) == 0);
				p = strstr(c.err, "An earlier check of this volume, since the disk was attached, found");
				CHECK((p != NULL) == (strstr(k[i].reply, "earlier_finding") != NULL));
				CHECK(p == NULL || (p > conf && strstr(p, "Nothing was changed. Run Windows chkdsk.") != NULL));
				/* what clears the finding, and that this solves nothing */
				CHECK(p == NULL || (strstr(p, "unplugged and attached again, this Mac no longer knows") != NULL &&
						    strstr(p, "does not repair the volume") != NULL));
				cap_free(&c);
				fclose(in);
			}

		/* journal-clear needs a clean volume: nothing about the name walk */
		g_status_reply = k[0].status;
		in = tmpfile();
		fputs("L\n12345678\n", in);
		rewind(in);
		rc = run_priv(&c, &hk, in, 3, jclear);
		CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_OK);
		CHECK(strstr(c.err, "file names") == NULL);
		cap_free(&c);
		fclose(in);
		g_status_reply = NULL;
		/* the text of the code itself, as `status` shows it, is not the one of a failed check */
		CHECK(strstr(ntfsmac_cli_reason_text("NAMES_TIMED_OUT"), limits) != NULL);
		CHECK(strstr(ntfsmac_cli_reason_text("NAMES_TIMED_OUT"), "No check that was made failed.") != NULL);
	}
	CHECK(strstr(ntfsmac_cli_reason_text("CHECK_FAILED"), "names") == NULL);

	/* the time limit helper (U17 finding 2: a prompt that never returns) */
	{
		int v = 0;

		CHECK(ntfsmac_cli_run_with_timeout(quick_fn, &v, 2000));
		CHECK_EQ_INT(v, 7);
		CHECK(!ntfsmac_cli_run_with_timeout(slow_fn, NULL, 100));
		CHECK(!ntfsmac_cli_run_with_timeout(NULL, NULL, 100));
	}
}

/* ---------------- 12 ---------------- */

/*
 * U-CTL-CLI-12 (T-M7-104): the help text says how this build takes journal-clear and repair. In a
 * root-only build (the product) there is no dialog, so the text names `sudo` and no dialog. The
 * `status` request before the confirmation has the time limit of every other request on the socket.
 */
static void test_help_and_limit(void)
{
	ntfsmac_cli_priv_hooks hk = {pf_acquire, pf_release, pf_xchg, pf_is_root, pf_sock, NULL,
				     pf_root_only, NULL, NULL, NULL};
	char *help[] = {"ntfsmac", "--help"};
	char *wrong[] = {"ntfsmac", "frobnicate"};
	char *jc[] = {"ntfsmac", "journal-clear", "--label", "L", "--serial", "12345678", "disk4s1"};
	int only, w;
	cap c;

	for (only = 0; only < 2; only++)
		for (w = 0; w < 2; w++) { /* asked for: on stdout; after a usage error: on stderr */
			const char *t;

			pf_reset(NULL);
			g_pf.root_only = only;
			cap_open(&c);
			CHECK_EQ_INT(ntfsmac_cli_main_hooks(2, w ? wrong : help, c.ctx.out, c.ctx.err, &hk),
				     w ? NTFSMAC_CLI_EXIT_USAGE : NTFSMAC_CLI_EXIT_OK);
			cap_close(&c);
			t = strstr(w ? c.err : c.out, "journal-clear and repair ");
			CHECK(t != NULL);
			if (t != NULL) {
				CHECK((strstr(t, "`sudo`") != NULL) == (only != 0));
				CHECK((strstr(t, "dialog") != NULL) == (only == 0));
				CHECK((strstr(t, "password") != NULL) == (only == 0));
				CHECK(strstr(t, "shown by `list`") != NULL && strstr(t, "refuse --socket") != NULL);
			}
			cap_free(&c);
		}

	g_status_timeout = 0;
	run_priv(&c, &hk, NULL, 7, jc);
	CHECK_EQ_INT(g_status_calls, 1);
	CHECK_EQ_INT(g_status_timeout, NTFSMAC_CLI_SOCKET_TIMEOUT_MS);
	cap_free(&c);
}

/* ---------------- 13 ---------------- */

/*
 * U-CTL-CLI-13 (T-M7-106): every command that takes the name of a disk refuses a wrong one with exit
 * status 2 and an example, before a connect (there is no daemon at the path, which would be status 3),
 * before anything is typed and before a request. The longest good name gets past the check.
 */
static void test_disk_names(void)
{
	static const char *const bad[] = {"foo", "", "disk", "disks1", "disk4s", "disk4s1s2", "disk4 ",
					  "../../etc", "/dev/disk4s1", "rdisk4", "disk1234567",
					  "disk4s1234567"};
	static const struct {
		const char *cmd, *opt;
		bool priv;
	} k[] = {
		{"status", NULL, false},       {"mount", NULL, false},
		{"mount", "--ro", false},      {"unmount", NULL, false},
		{"unmount", "--force", false}, {"journal-clear", NULL, true},
		{"repair", "--clear-dirty", true}, {"repair", "--sync-mirror", true},
	};
	ntfsmac_cli_priv_hooks hk = {pf_acquire, pf_release, pf_xchg, pf_is_root, pf_sock, NULL,
				     pf_root_only, NULL, NULL, NULL};
	size_t i, n;

	for (i = 0; i < sizeof k / sizeof k[0]; i++)
		for (n = 0; n <= sizeof bad / sizeof bad[0]; n++) {
			bool good = n == sizeof bad / sizeof bad[0];
			char *a[10];
			int argc = 0, rc;
			cap c;

			a[argc++] = (char *)"ntfsmac";
			if (!k[i].priv) {
				a[argc++] = (char *)"--socket";
				a[argc++] = (char *)"/nonexistent/ntfsmac-test";
			}
			a[argc++] = (char *)k[i].cmd;
			if (k[i].opt != NULL)
				a[argc++] = (char *)k[i].opt;
			if (k[i].priv) {
				a[argc++] = (char *)"--label";
				a[argc++] = (char *)"L";
				a[argc++] = (char *)"--serial";
				a[argc++] = (char *)"12345678";
			}
			a[argc++] = (char *)(good ? "disk123456s123456" : bad[n]);
			rc = run_priv(&c, &hk, NULL, argc, a);
			if (good) {
				CHECK_EQ_INT(rc, k[i].priv ? NTFSMAC_CLI_EXIT_OK : NTFSMAC_CLI_EXIT_UNAVAILABLE);
				CHECK_EQ_INT(g_pf.xchg_calls, k[i].priv ? 1 : 0);
			} else {
				if (rc != NTFSMAC_CLI_EXIT_USAGE)
					fprintf(stderr, "%s \"%s\": exit %d\n", k[i].cmd, bad[n], rc);
				CHECK_EQ_INT(rc, NTFSMAC_CLI_EXIT_USAGE);
				CHECK(strstr(c.err, "for example disk4s1") != NULL);
				CHECK_EQ_INT(g_status_calls + g_pf.acquire_calls + g_pf.xchg_calls, 0);
			}
			cap_free(&c);
		}
}

/* ---------------- 15 ---------------- */

/*
 * U-CTL-CLI-15 (T-M7-167): `--version` prints one line on stdout and exits 0, for anybody and without a
 * daemon. With a listener at the path of --socket, no connection arrives. The help text names the option.
 */
static void test_version(void)
{
	static const char want[] = "ntfsmac " NTFSMAC_TEST_VERSION ", protocol 1\n";
	const char *t = getenv("TMPDIR");
	struct sockaddr_un sa;
	char *plain[] = {"ntfsmac", "--version"};
	char *sock[] = {"ntfsmac", "--socket", sa.sun_path, "--version"};
	char *extra[] = {"ntfsmac", "--version", "list"};
	char *help[] = {"ntfsmac", "--help"};
	char d[128];
	cap c;
	int fd;

	cap_open(&c);
	CHECK_EQ_INT(ntfsmac_cli_main(2, plain, c.ctx.out, c.ctx.err), NTFSMAC_CLI_EXIT_OK);
	cap_close(&c);
	CHECK(strcmp(c.out, want) == 0);
	CHECK_EQ_INT(c.errlen, 0);
	cap_free(&c);

	snprintf(d, sizeof d, "%s%sntfsmac-ver-XXXXXX", t != NULL ? t : "/tmp",
		 (t != NULL && t[strlen(t) - 1] == '/') ? "" : "/");
	REQUIRE(mkdtemp(d) != NULL);
	memset(&sa, 0, sizeof sa);
	sa.sun_family = AF_UNIX;
	REQUIRE(snprintf(sa.sun_path, sizeof sa.sun_path, "%s/s", d) < (int)sizeof sa.sun_path);
	fd = socket(AF_UNIX, SOCK_STREAM, 0);
	REQUIRE(fd >= 0 && bind(fd, (struct sockaddr *)&sa, sizeof sa) == 0 && listen(fd, 4) == 0);
	CHECK(fcntl(fd, F_SETFL, O_NONBLOCK) == 0);
	cap_open(&c);
	CHECK_EQ_INT(ntfsmac_cli_main(4, sock, c.ctx.out, c.ctx.err), NTFSMAC_CLI_EXIT_OK);
	cap_close(&c);
	CHECK(strcmp(c.out, want) == 0);
	cap_free(&c);
	CHECK(accept(fd, NULL, NULL) < 0 && (errno == EAGAIN || errno == EWOULDBLOCK));
	close(fd);
	unlink(sa.sun_path);
	rmdir(d);

	cap_open(&c);
	CHECK_EQ_INT(ntfsmac_cli_main(3, extra, c.ctx.out, c.ctx.err), NTFSMAC_CLI_EXIT_USAGE);
	cap_close(&c);
	CHECK_EQ_INT(c.outlen, 0);
	CHECK(strstr(c.err, "--version takes no arguments") != NULL);
	cap_free(&c);

	cap_open(&c);
	CHECK_EQ_INT(ntfsmac_cli_main(2, help, c.ctx.out, c.ctx.err), NTFSMAC_CLI_EXIT_OK);
	cap_close(&c);
	CHECK(strstr(c.out, "ntfsmac --version") != NULL);
	cap_free(&c);
}

int main(void)
{
	test_tables();
	test_req();
	test_safe();
	test_render();
	test_vreasons();
	test_reasons_doc();
	test_end_to_end();
	test_server_uid();
	test_early_close();
	test_privileged();
	test_help_and_limit();
	test_disk_names();
	test_version();
	if (g_failures != 0) {
		fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	return 0;
}

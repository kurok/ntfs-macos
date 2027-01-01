/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-CTL-PARSE-01..04: the strict request parser (ctl_parse.c).
 *   01 every command parses to the fields of section 3.4
 *   02 every kind of malformed JSON is BAD_JSON or BAD_FIELD, never OK
 *   03 oversize lines, unknown commands, misplaced and malformed fields
 *   04 escapes, UTF-8 and the wire-name tables
 *   05 control code points (C0, DEL, C1) in any string value
 *   06 the field `serial` of mount and unmount (T-M7-174)
 */
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "ctl_priv.h"

#define GOOD_AUTH_P "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff"
#define P(s) ntfsmac_ctl_parse_request((s), strlen(s), &r)

static void test_valid(void)
{
	ntfsmac_ctl_request r;

	CHECK_EQ_INT(P("{\"cmd\":\"list\"}"), NTFSMAC_CTL_PARSE_OK);
	CHECK_EQ_INT(r.cmd, NTFSMAC_CTL_CMD_LIST);
	CHECK_EQ_INT(P("  {  \"cmd\" : \"doctor\" }  \t"), NTFSMAC_CTL_PARSE_OK);
	CHECK_EQ_INT(r.cmd, NTFSMAC_CTL_CMD_DOCTOR);
	/* T-M7-167: no fields, as `list` and `doctor` */
	CHECK_EQ_INT(P("{\"cmd\":\"version\"}"), NTFSMAC_CTL_PARSE_OK);
	CHECK(strcmp(ntfsmac_ctl_cmd_name(r.cmd), "version") == 0);
	CHECK_EQ_INT(P("{\"cmd\":\"version\",\"bsd\":\"disk4s1\"}"), NTFSMAC_CTL_PARSE_BAD_FIELD);
	CHECK_EQ_INT(P("{\"cmd\":\"version\",\"force\":true}"), NTFSMAC_CTL_PARSE_BAD_FIELD);
	CHECK_EQ_INT(P("{\"cmd\":\"version\",\"protocol\":\"1\"}"), NTFSMAC_CTL_PARSE_BAD_FIELD);

	CHECK_EQ_INT(P("{\"cmd\":\"status\",\"bsd\":\"disk4s1\"}"), NTFSMAC_CTL_PARSE_OK);
	CHECK_EQ_INT(r.cmd, NTFSMAC_CTL_CMD_STATUS);
	CHECK(strcmp(r.bsd, "disk4s1") == 0);

	/* key order does not matter */
	CHECK_EQ_INT(P("{\"bsd\":\"disk12\",\"cmd\":\"mount\",\"mode\":\"ro\"}"), NTFSMAC_CTL_PARSE_OK);
	CHECK_EQ_INT(r.cmd, NTFSMAC_CTL_CMD_MOUNT);
	CHECK(r.read_only);
	CHECK_EQ_INT(P("{\"cmd\":\"mount\",\"bsd\":\"disk12\",\"mode\":\"auto\"}"), NTFSMAC_CTL_PARSE_OK);
	CHECK(!r.read_only);
	CHECK_EQ_INT(P("{\"cmd\":\"mount\",\"bsd\":\"disk12\"}"), NTFSMAC_CTL_PARSE_OK);
	CHECK(!r.read_only);

	CHECK_EQ_INT(P("{\"cmd\":\"unmount\",\"bsd\":\"disk3s2\",\"force\":true}"), NTFSMAC_CTL_PARSE_OK);
	CHECK(r.force);
	CHECK_EQ_INT(P("{\"cmd\":\"unmount\",\"bsd\":\"disk3s2\"}"), NTFSMAC_CTL_PARSE_OK);
	CHECK(!r.force);

	CHECK_EQ_INT(P("{\"cmd\":\"journal_clear\",\"bsd\":\"disk3s2\",\"confirm_label\":\"My Disk\","
		       "\"confirm_serial\":\"0a1B2c3D\",\"auth\":\"" GOOD_AUTH_P "\"}"),
		     NTFSMAC_CTL_PARSE_OK);
	CHECK_EQ_INT(r.cmd, NTFSMAC_CTL_CMD_JOURNAL_CLEAR);
	CHECK(strcmp(r.confirm_label, "My Disk") == 0);
	CHECK(strcmp(r.confirm_serial, "0A1B2C3D") == 0); /* normalised to upper case */
	CHECK(r.has_auth && r.auth[0] == 0x00 && r.auth[1] == 0x11 && r.auth[31] == 0xff);

	/* `auth` may be absent: check 4 refuses it, the parser does not */
	CHECK_EQ_INT(P("{\"cmd\":\"repair\",\"bsd\":\"disk3s2\",\"action\":\"sync_mirror\","
		       "\"confirm_label\":\"X\",\"confirm_serial\":\"00000000\"}"),
		     NTFSMAC_CTL_PARSE_OK);
	CHECK(!r.has_auth);
	CHECK_EQ_INT(r.action, NTFSMAC_CTL_REPAIR_SYNC_MIRROR);
	CHECK_EQ_INT(P("{\"cmd\":\"repair\",\"bsd\":\"disk3s2\",\"action\":\"clear_dirty\","
		       "\"confirm_label\":\"X\",\"confirm_serial\":\"00000000\"}"),
		     NTFSMAC_CTL_PARSE_OK);
	CHECK_EQ_INT(r.action, NTFSMAC_CTL_REPAIR_CLEAR_DIRTY);
}

static void test_bad_json(void)
{
	static const char *const bad[] = {
		"", " ", "{", "}", "[]", "null", "true", "\"cmd\"", "12", "{\"cmd\"", "{\"cmd\":",
		"{\"cmd\":\"list\"", "{\"cmd\":\"list\",}", "{,\"cmd\":\"list\"}",
		"{\"cmd\":\"list\"}}", "{\"cmd\":\"list\"} x", "{\"cmd\":\"list\"}{\"cmd\":\"list\"}",
		"{cmd:\"list\"}", "{'cmd':'list'}", "{\"cmd\" \"list\"}", "{\"cmd\":\"list\" \"bsd\":\"x\"}",
		"{\"cmd\":\"li", "{\"cmd\":\"list\\", "{\"cmd\":\"l\\x\"}", "{\"cmd\":\"l\\u12\"}",
		"{\"cmd\":\"l\\uZZZZ\"}", "{\"cmd\":\"\\ud800\"}", "{\"cmd\":\"\\udc00\"}",
		"{\"cmd\":\"\\ud800\\u0041\"}", "{\"cmd\":\"\\u0000\"}",
		"{\"cmd\":\"lis\x01t\"}", "{\"cmd\":\"list\n\"}", "{\"cmd\":\"\xc3\"}", "{\"cmd\":\"\xff\"}",
		"{\"cmd\":\"\xc0\x80\"}", "{\"cmd\":\"\xed\xa0\x80\"}", "{\"cmd\":\"\xf4\x90\x80\x80\"}",
		"{\"cmd\":\"\xe0\x80\x80\"}", "\xef\xbb\xbf{\"cmd\":\"list\"}",
		"{\"force\":tru}", "{\"force\":fals}", "{\"force\":True}", "{\"cmd\":\"list\"} //",
	};
	size_t i;

	for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
		ntfsmac_ctl_request r;
		ntfsmac_ctl_parse_result res = ntfsmac_ctl_parse_request(bad[i], strlen(bad[i]), &r);

		if (res == NTFSMAC_CTL_PARSE_OK)
			fprintf(stderr, "accepted bad input #%zu: %s\n", i, bad[i]);
		CHECK(res != NTFSMAC_CTL_PARSE_OK);
	}
	/* those that are plain syntax errors */
	{
		ntfsmac_ctl_request r;

		CHECK_EQ_INT(P(""), NTFSMAC_CTL_PARSE_BAD_JSON);
		CHECK_EQ_INT(P("[]"), NTFSMAC_CTL_PARSE_BAD_JSON);
		CHECK_EQ_INT(P("{\"cmd\":\"list\"} x"), NTFSMAC_CTL_PARSE_BAD_JSON);
		CHECK_EQ_INT(P("{\"cmd\":\"list\",}"), NTFSMAC_CTL_PARSE_BAD_JSON);
		CHECK_EQ_INT(P("{\"cmd\":\"\xff\"}"), NTFSMAC_CTL_PARSE_BAD_JSON);
	}
	/* an embedded NUL ends no string and is not accepted anywhere */
	{
		ntfsmac_ctl_request r;
		const char nul1[] = "{\"cmd\":\"list\"}\0";
		const char nul2[] = "{\"cmd\":\"li\0st\"}";

		CHECK_EQ_INT(ntfsmac_ctl_parse_request(nul1, sizeof nul1 - 1, &r), NTFSMAC_CTL_PARSE_BAD_JSON);
		CHECK_EQ_INT(ntfsmac_ctl_parse_request(nul2, sizeof nul2 - 1, &r), NTFSMAC_CTL_PARSE_BAD_JSON);
	}
}

static void test_fields(void)
{
	ntfsmac_ctl_request r;
	char big[NTFSMAC_CTL_LINE_MAX + 64];
	size_t n;

	/* too long */
	memset(big, 'a', sizeof big);
	CHECK_EQ_INT(ntfsmac_ctl_parse_request(big, NTFSMAC_CTL_LINE_MAX + 1, &r), NTFSMAC_CTL_PARSE_TOO_LONG);
	CHECK_EQ_INT(ntfsmac_ctl_parse_request(big, sizeof big, &r), NTFSMAC_CTL_PARSE_TOO_LONG);
	/* exactly the limit is judged by its content, not by its length */
	CHECK_EQ_INT(ntfsmac_ctl_parse_request(big, NTFSMAC_CTL_LINE_MAX, &r), NTFSMAC_CTL_PARSE_BAD_JSON);
	CHECK_EQ_INT(ntfsmac_ctl_parse_request(NULL, 0, &r), NTFSMAC_CTL_PARSE_BAD_JSON);
	CHECK_EQ_INT(ntfsmac_ctl_parse_request("{}", 2, NULL), NTFSMAC_CTL_PARSE_BAD_JSON);

	/* a very long value for a field with a limit */
	n = (size_t)snprintf(big, sizeof big, "{\"cmd\":\"status\",\"bsd\":\"disk");
	memset(big + n, '1', 3000);
	strcpy(big + n + 3000, "\"}");
	CHECK_EQ_INT(ntfsmac_ctl_parse_request(big, strlen(big), &r), NTFSMAC_CTL_PARSE_BAD_FIELD);

	/* commands */
	CHECK_EQ_INT(P("{}"), NTFSMAC_CTL_PARSE_UNKNOWN_COMMAND);
	CHECK_EQ_INT(P("{\"bsd\":\"disk1\"}"), NTFSMAC_CTL_PARSE_UNKNOWN_COMMAND);
	CHECK_EQ_INT(P("{\"cmd\":\"reboot\"}"), NTFSMAC_CTL_PARSE_UNKNOWN_COMMAND);
	CHECK_EQ_INT(P("{\"cmd\":\"LIST\"}"), NTFSMAC_CTL_PARSE_UNKNOWN_COMMAND);
	CHECK_EQ_INT(P("{\"cmd\":\"journal-clear\"}"), NTFSMAC_CTL_PARSE_UNKNOWN_COMMAND);
	CHECK_EQ_INT(P("{\"cmd\":\"\"}"), NTFSMAC_CTL_PARSE_UNKNOWN_COMMAND);
	CHECK_EQ_INT(P("{\"cmd\":\"this_command_name_is_far_too_long\"}"), NTFSMAC_CTL_PARSE_UNKNOWN_COMMAND);

	/* unknown, duplicate, misplaced and missing fields */
	CHECK_EQ_INT(P("{\"cmd\":\"list\",\"x\":\"y\"}"), NTFSMAC_CTL_PARSE_BAD_FIELD);
	CHECK_EQ_INT(P("{\"cmd\":\"list\",\"bsd\":\"disk1\"}"), NTFSMAC_CTL_PARSE_BAD_FIELD);
	CHECK_EQ_INT(P("{\"cmd\":\"list\",\"cmd\":\"list\"}"), NTFSMAC_CTL_PARSE_BAD_FIELD);
	CHECK_EQ_INT(P("{\"cmd\":\"status\",\"bsd\":\"disk1\",\"bsd\":\"disk2\"}"), NTFSMAC_CTL_PARSE_BAD_FIELD);
	CHECK_EQ_INT(P("{\"cmd\":\"status\"}"), NTFSMAC_CTL_PARSE_BAD_FIELD);
	CHECK_EQ_INT(P("{\"cmd\":\"status\",\"bsd\":\"disk1\",\"force\":true}"), NTFSMAC_CTL_PARSE_BAD_FIELD);
	CHECK_EQ_INT(P("{\"cmd\":\"unmount\",\"bsd\":\"disk1\",\"mode\":\"ro\"}"), NTFSMAC_CTL_PARSE_BAD_FIELD);
	CHECK_EQ_INT(P("{\"cmd\":\"mount\",\"bsd\":\"disk1\",\"auth\":\"" GOOD_AUTH_P "\"}"), NTFSMAC_CTL_PARSE_BAD_FIELD);
	CHECK_EQ_INT(P("{\"cmd\":\"journal_clear\",\"bsd\":\"disk1\"}"), NTFSMAC_CTL_PARSE_BAD_FIELD);
	CHECK_EQ_INT(P("{\"cmd\":\"repair\",\"bsd\":\"disk1\",\"confirm_label\":\"x\","
		       "\"confirm_serial\":\"00000000\"}"), NTFSMAC_CTL_PARSE_BAD_FIELD); /* no action */
	CHECK_EQ_INT(P("{\"cmd\":\"journal_clear\",\"bsd\":\"disk1\",\"confirm_label\":\"x\","
		       "\"confirm_serial\":\"00000000\",\"action\":\"clear_dirty\"}"), NTFSMAC_CTL_PARSE_BAD_FIELD);

	/* wrong value types */
	CHECK_EQ_INT(P("{\"cmd\":\"status\",\"bsd\":5}"), NTFSMAC_CTL_PARSE_BAD_FIELD);
	CHECK_EQ_INT(P("{\"cmd\":\"status\",\"bsd\":null}"), NTFSMAC_CTL_PARSE_BAD_FIELD);
	CHECK_EQ_INT(P("{\"cmd\":\"status\",\"bsd\":[\"disk1\"]}"), NTFSMAC_CTL_PARSE_BAD_FIELD);
	CHECK_EQ_INT(P("{\"cmd\":\"status\",\"bsd\":{}}"), NTFSMAC_CTL_PARSE_BAD_FIELD);
	CHECK_EQ_INT(P("{\"cmd\":5}"), NTFSMAC_CTL_PARSE_BAD_FIELD);
	CHECK_EQ_INT(P("{\"cmd\":\"unmount\",\"bsd\":\"disk1\",\"force\":\"true\"}"), NTFSMAC_CTL_PARSE_BAD_FIELD);
	CHECK_EQ_INT(P("{\"cmd\":\"unmount\",\"bsd\":\"disk1\",\"force\":1}"), NTFSMAC_CTL_PARSE_BAD_FIELD);
	CHECK_EQ_INT(P("{\"cmd\":\"unmount\",\"bsd\":\"disk1\",\"force\":null}"), NTFSMAC_CTL_PARSE_BAD_FIELD);

	/* field values */
	CHECK_EQ_INT(P("{\"cmd\":\"mount\",\"bsd\":\"disk1\",\"mode\":\"rw\"}"), NTFSMAC_CTL_PARSE_BAD_FIELD);
	CHECK_EQ_INT(P("{\"cmd\":\"mount\",\"bsd\":\"disk1\",\"mode\":\"RO\"}"), NTFSMAC_CTL_PARSE_BAD_FIELD);
	CHECK_EQ_INT(P("{\"cmd\":\"repair\",\"bsd\":\"disk1\",\"action\":\"format\",\"confirm_label\":\"x\","
		       "\"confirm_serial\":\"00000000\"}"), NTFSMAC_CTL_PARSE_BAD_FIELD);
	CHECK_EQ_INT(P("{\"cmd\":\"journal_clear\",\"bsd\":\"disk1\",\"confirm_label\":\"\","
		       "\"confirm_serial\":\"00000000\"}"), NTFSMAC_CTL_PARSE_BAD_FIELD);
	CHECK_EQ_INT(P("{\"cmd\":\"journal_clear\",\"bsd\":\"disk1\",\"confirm_label\":\"x\","
		       "\"confirm_serial\":\"0000000\"}"), NTFSMAC_CTL_PARSE_BAD_FIELD);
	CHECK_EQ_INT(P("{\"cmd\":\"journal_clear\",\"bsd\":\"disk1\",\"confirm_label\":\"x\","
		       "\"confirm_serial\":\"000000000\"}"), NTFSMAC_CTL_PARSE_BAD_FIELD);
	CHECK_EQ_INT(P("{\"cmd\":\"journal_clear\",\"bsd\":\"disk1\",\"confirm_label\":\"x\","
		       "\"confirm_serial\":\"0000000G\"}"), NTFSMAC_CTL_PARSE_BAD_FIELD);
	CHECK_EQ_INT(P("{\"cmd\":\"journal_clear\",\"bsd\":\"disk1\",\"confirm_label\":\"x\","
		       "\"confirm_serial\":\"00000000\",\"auth\":\"abcd\"}"), NTFSMAC_CTL_PARSE_BAD_FIELD);
	CHECK_EQ_INT(P("{\"cmd\":\"journal_clear\",\"bsd\":\"disk1\",\"confirm_label\":\"x\","
		       "\"confirm_serial\":\"00000000\",\"auth\":\"" GOOD_AUTH_P "00\"}"), NTFSMAC_CTL_PARSE_BAD_FIELD);
	CHECK_EQ_INT(P("{\"cmd\":\"journal_clear\",\"bsd\":\"disk1\",\"confirm_label\":\"x\","
		       "\"confirm_serial\":\"00000000\",\"auth\":\"g011223344556677889900aabbccddeeff"
		       "00112233445566778899aabbccddee\"}"), NTFSMAC_CTL_PARSE_BAD_FIELD);
	/* a label of 255 bytes is the longest */
	{
		char line[600];

		n = (size_t)snprintf(line, sizeof line, "{\"cmd\":\"journal_clear\",\"bsd\":\"disk1\","
				     "\"confirm_serial\":\"00000000\",\"confirm_label\":\"");
		memset(line + n, 'a', 255);
		strcpy(line + n + 255, "\"}");
		CHECK_EQ_INT(ntfsmac_ctl_parse_request(line, strlen(line), &r), NTFSMAC_CTL_PARSE_OK);
		CHECK_EQ_INT(strlen(r.confirm_label), 255);
		strcpy(line + n + 256 - 1, "a\"}");
		CHECK_EQ_INT(ntfsmac_ctl_parse_request(line, strlen(line), &r), NTFSMAC_CTL_PARSE_BAD_FIELD);
	}
}

/* U-CTL-PARSE-06 (T-M7-174): only the form that `status` sends, only on mount and unmount. */
static void test_serial(void)
{
	static const char *const bad[] = {
		"\"\"", "\"0x\"", "\"0x0123456789ABCDE\"", "\"0x0123456789ABCDEF0\"", "\"0123456789ABCDEF\"",
		"\"0123456789ABCDEF01\"", "\"0X0123456789ABCDEF\"", "\"0x0123456789abcdef\"", "\"0x0123456789ABCDEf\"",
		"\"0x0123456789ABCDEG\"", "\" 0x123456789ABCDEF\"", "\"0x+123456789ABCDEF\"", "\"0x 123456789ABCDEF\"",
		"\"0x0123456789ABCD\\u00e9\"", "\"0x0123456789ABCDE\\u0001\"", "1311768467463790320", "true", "null", "{}",
		"[\"0x0123456789ABCDEF\"]",
	};
	static const char *const other[] = {
		"\"cmd\":\"list\"", "\"cmd\":\"doctor\"", "\"cmd\":\"version\"", "\"cmd\":\"status\",\"bsd\":\"disk4s1\"",
		"\"cmd\":\"journal_clear\",\"bsd\":\"disk4s1\",\"confirm_label\":\"x\",\"confirm_serial\":\"00000000\"",
		("\"cmd\":\"repair\",\"bsd\":\"disk4s1\",\"action\":\"clear_dirty\",\"confirm_label\":\"x\","
		"\"confirm_serial\":\"00000000\""),
	};
	static const char *const cmds[] = {"mount", "unmount"};
	ntfsmac_ctl_request r;
	char line[256];
	size_t c, i;

	for (c = 0; c < 2; c++) {
		snprintf(line, sizeof line, "{\"cmd\":\"%s\",\"bsd\":\"disk4s1\",\"serial\":\"0x0123456789ABCDEF\"}", cmds[c]);
		CHECK_EQ_INT(P(line), NTFSMAC_CTL_PARSE_OK);
		CHECK(r.has_serial && r.serial == 0x0123456789ABCDEFull);
		snprintf(line, sizeof line, "{\"serial\":\"0xFEDCBA9876543210\",\"cmd\":\"%s\",\"bsd\":\"disk4s1\"}", cmds[c]);
		CHECK_EQ_INT(P(line), NTFSMAC_CTL_PARSE_OK);
		CHECK(r.has_serial && r.serial == 0xFEDCBA9876543210ull);
		/* `status` sends this form for a number that was not read: the daemon refuses it, not the parser */
		snprintf(line, sizeof line, "{\"cmd\":\"%s\",\"bsd\":\"disk4s1\",\"serial\":\"0x0000000000000000\"}", cmds[c]);
		CHECK_EQ_INT(P(line), NTFSMAC_CTL_PARSE_OK);
		CHECK(r.has_serial && r.serial == 0);
		snprintf(line, sizeof line, "{\"cmd\":\"%s\",\"bsd\":\"disk4s1\"}", cmds[c]);
		CHECK_EQ_INT(P(line), NTFSMAC_CTL_PARSE_OK);
		CHECK(!r.has_serial);
		snprintf(line, sizeof line, "{\"cmd\":\"%s\",\"bsd\":\"disk4s1\",\"serial\":\"0x0123456789ABCDEF\","
			 "\"serial\":\"0x0123456789ABCDEF\"}", cmds[c]);
		CHECK_EQ_INT(P(line), NTFSMAC_CTL_PARSE_BAD_FIELD);
		snprintf(line, sizeof line, "{\"cmd\":\"%s\",\"serial\":\"0x0123456789ABCDEF\"}", cmds[c]); /* no bsd */
		CHECK_EQ_INT(P(line), NTFSMAC_CTL_PARSE_BAD_FIELD);
		for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
			snprintf(line, sizeof line, "{\"cmd\":\"%s\",\"bsd\":\"disk4s1\",\"serial\":%s}", cmds[c], bad[i]);
			if (P(line) != NTFSMAC_CTL_PARSE_BAD_FIELD)
				fprintf(stderr, "accepted or another error: %s\n", line);
			CHECK_EQ_INT(P(line), NTFSMAC_CTL_PARSE_BAD_FIELD);
		}
	}
	CHECK_EQ_INT(P("{\"cmd\":\"mount\",\"bsd\":\"disk4s1\",\"mode\":\"ro\",\"serial\":\"0x0123456789ABCDEF\"}"), NTFSMAC_CTL_PARSE_OK);
	CHECK(r.read_only && r.has_serial);
	CHECK_EQ_INT(P("{\"cmd\":\"unmount\",\"bsd\":\"disk4s1\",\"serial\":\"0x0123456789ABCDEF\",\"force\":true}"), NTFSMAC_CTL_PARSE_OK);
	CHECK(r.force && r.has_serial);
	for (i = 0; i < sizeof other / sizeof other[0]; i++) {
		snprintf(line, sizeof line, "{%s}", other[i]);
		CHECK_EQ_INT(P(line), NTFSMAC_CTL_PARSE_OK);
		snprintf(line, sizeof line, "{%s,\"serial\":\"0x0123456789ABCDEF\"}", other[i]);
		CHECK_EQ_INT(P(line), NTFSMAC_CTL_PARSE_BAD_FIELD);
	}
}

static void test_bsd(void)
{
	static const char *const good[] = {"disk0", "disk4", "disk4s1", "disk123s456", "disk999999",
					   "disk123456s123456"};
	static const char *const bad[] = {"", "disk", "disks1", "disk4s", "disk4s1s", "disk4s1s2", "Disk4",
					  "/dev/disk4", "../disk4", "disk4 ", " disk4", "disk4\n", "disk-1",
					  "rdisk4", "disk4s1/", "disk4/../x", "disk1234567", "disk4s1234567",
					  "disk1234567890",
					  "disk٣", "disk4;ls", "disk4\"", "diskx"};
	size_t i;

	for (i = 0; i < sizeof good / sizeof good[0]; i++)
		CHECK(ntfsmac_ctl_bsd_valid(good[i]));
	for (i = 0; i < sizeof bad / sizeof bad[0]; i++)
		CHECK(!ntfsmac_ctl_bsd_valid(bad[i]));
	CHECK(!ntfsmac_ctl_bsd_valid(NULL));
}

static void test_escapes(void)
{
	ntfsmac_ctl_request r;

	/* escapes decode; UTF-8 passes; the key may use an escape too */
	CHECK_EQ_INT(P("{\"cmd\":\"journal_clear\",\"bsd\":\"disk1\",\"confirm_serial\":\"00000000\","
		       "\"confirm_label\":\"a\\\"b\\\\c\\/d\\u00e9\\ud83d\\ude00 \xc3\xa9\"}"),
		     NTFSMAC_CTL_PARSE_OK);
	CHECK(strcmp(r.confirm_label, "a\"b\\c/d\xc3\xa9\xf0\x9f\x98\x80 \xc3\xa9") == 0);
	CHECK_EQ_INT(P("{\"c\\u006dd\":\"li\\u0073t\"}"), NTFSMAC_CTL_PARSE_OK);
	CHECK_EQ_INT(r.cmd, NTFSMAC_CTL_CMD_LIST);
	/* a label can hold no control code point, not even through an escape (see test_control) */
	CHECK_EQ_INT(P("{\"cmd\":\"journal_clear\",\"bsd\":\"disk1\",\"confirm_serial\":\"00000000\","
		       "\"confirm_label\":\"a\\nb\"}"), NTFSMAC_CTL_PARSE_BAD_FIELD);
}

/* U-CTL-PARSE-05: control code points are refused in every string value. */
static void test_control(void)
{
	ntfsmac_ctl_request r;
	static const char *const bad[] = {
		"a\\u0001b", "a\\u001fb", "a\\tb", "a\\rb", "a\\nb", "a\\bb", "a\\fb",
		"a\\u007fb",                    /* DEL */
		"a\\u0080b", "a\\u009bb", "a\\u009fb", /* C1, escaped */
		("a\x7f" "b"),                   /* DEL, raw */
		("a\xc2\x80" "b"), ("a\xc2\x9b" "b"), ("a\xc2\x9f" "b"), /* C1, raw */
		"\\u001b[31m",                   /* escape sequence */
	};
	static const char *const good[] = {
		"a b", "caf\xc3\xa9",
		"a\\u00a0b",   /* U+00A0, first code point after C1 */
		("a\xc2\xa0" "b"),
		"a\\u0020b",   /* a space is not a control */
		"a\\u007eb",   /* tilde */
	};
	char line[300];
	unsigned i;

	for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
		snprintf(line, sizeof line, "{\"cmd\":\"journal_clear\",\"bsd\":\"disk1\","
			 "\"confirm_serial\":\"00000000\",\"confirm_label\":\"%s\"}", bad[i]);
		if (ntfsmac_ctl_parse_request(line, strlen(line), &r) != NTFSMAC_CTL_PARSE_BAD_FIELD)
			fprintf(stderr, "control value %u accepted\n", i);
		CHECK_EQ_INT(ntfsmac_ctl_parse_request(line, strlen(line), &r), NTFSMAC_CTL_PARSE_BAD_FIELD);
		CHECK_EQ_INT(r.cmd, 0);
		CHECK_EQ_INT(r.confirm_label[0], 0); /* nothing is handed on */
	}
	for (i = 0; i < sizeof good / sizeof good[0]; i++) {
		snprintf(line, sizeof line, "{\"cmd\":\"journal_clear\",\"bsd\":\"disk1\","
			 "\"confirm_serial\":\"00000000\",\"confirm_label\":\"%s\"}", good[i]);
		CHECK_EQ_INT(ntfsmac_ctl_parse_request(line, strlen(line), &r), NTFSMAC_CTL_PARSE_OK);
	}
	/* the other string fields too: a control code point is a bad field, not a mismatch */
	CHECK_EQ_INT(P("{\"cmd\":\"status\",\"bsd\":\"disk1\\u0001\"}"), NTFSMAC_CTL_PARSE_BAD_FIELD);
	CHECK_EQ_INT(P("{\"cmd\":\"mount\",\"bsd\":\"disk1\",\"mode\":\"ro\\n\"}"), NTFSMAC_CTL_PARSE_BAD_FIELD);
	CHECK_EQ_INT(P("{\"cmd\":\"repair\",\"bsd\":\"disk1\",\"action\":\"clear_dirty\\u009b\","
		       "\"confirm_label\":\"x\",\"confirm_serial\":\"00000000\"}"), NTFSMAC_CTL_PARSE_BAD_FIELD);
	CHECK_EQ_INT(P("{\"cmd\":\"journal_clear\",\"bsd\":\"disk1\",\"confirm_label\":\"x\","
		       "\"confirm_serial\":\"0000000\\u007f\"}"), NTFSMAC_CTL_PARSE_BAD_FIELD);
	CHECK_EQ_INT(P("{\"cmd\":\"journal_clear\",\"bsd\":\"disk1\",\"confirm_label\":\"x\","
		       "\"confirm_serial\":\"00000000\",\"auth\":\"\\u0001\"}"), NTFSMAC_CTL_PARSE_BAD_FIELD);
	/* a command name with a control code point is still just an unknown command */
	CHECK_EQ_INT(P("{\"cmd\":\"list\\n\"}"), NTFSMAC_CTL_PARSE_UNKNOWN_COMMAND);
}

static void test_names(void)
{
	CHECK(strcmp(ntfsmac_ctl_cmd_name(NTFSMAC_CTL_CMD_JOURNAL_CLEAR), "journal_clear") == 0);
	CHECK(strcmp(ntfsmac_ctl_cmd_name(NTFSMAC_CTL_CMD_COUNT_), "?") == 0);
	CHECK(strcmp(ntfsmac_ctl_error_name(NTFSMAC_CTL_ERR_BAD_JSON), "bad_json") == 0);
	CHECK(strcmp(ntfsmac_ctl_error_name((ntfsmac_ctl_error)99), "?") == 0);
	CHECK(strcmp(ntfsmac_ctl_refusal_name(NTFSMAC_CTL_REFUSE_SPAWNED_PROCESS), "spawned_process") == 0);
	CHECK(strcmp(ntfsmac_ctl_refusal_name((ntfsmac_ctl_refusal)-1), "?") == 0);
	CHECK(strcmp(ntfsmac_ctl_repair_action_name(NTFSMAC_CTL_REPAIR_CLEAR_DIRTY), "clear_dirty") == 0);
	CHECK(strcmp(ntfsmac_ctl_repair_action_name(NTFSMAC_CTL_REPAIR_SYNC_MIRROR), "sync_mirror") == 0);
	CHECK(strcmp(ntfsmac_ctl_repair_action_name(NTFSMAC_CTL_REPAIR_NONE), "?") == 0);
	CHECK(strcmp(ntfsmac_ctl_repair_action_name(NTFSMAC_CTL_REPAIR_COUNT_), "?") == 0);
	CHECK(strcmp(ntfsmac_ctl_repair_action_name((ntfsmac_ctl_repair_action)-1), "?") == 0);
	/* the name of "no action" is not an action */
	{
		ntfsmac_ctl_request r;

		CHECK_EQ_INT(P("{\"cmd\":\"repair\",\"bsd\":\"disk4\",\"action\":\"?\",\"confirm_label\":\"L\","
			       "\"confirm_serial\":\"12345678\"}"), NTFSMAC_CTL_PARSE_BAD_FIELD);
	}
}

/*
 * U-CTL-WIRE-01 (T-M7-105): the words of the protocol, written out. The daemon, the CLI and most tests
 * take them from ctl_proto.h, so none of these sees a word that changed there; an installed `ntfsmac`
 * of another version does. A new word is added here; a word that is here never changes.
 */
static void test_wire_words(void)
{
#define X2(id, word) word " "
#define X1(word) word " "
	CHECK(strcmp(NTFSMAC_CTL_CMD_LIST(X2), "list status mount unmount doctor version journal_clear repair ") == 0);
	CHECK(strcmp(NTFSMAC_CTL_REPAIR_ACTION_LIST(X2), "clear_dirty sync_mirror ") == 0);
	CHECK(strcmp(NTFSMAC_CTL_ERROR_LIST(X2), "bad_json line_too_long unknown_command bad_field denied "
						 "not_implemented failed internal ") == 0);
	CHECK(strcmp(NTFSMAC_CTL_REFUSAL_LIST(X2),
		     "peer_not_allowed not_admin spawned_process client_not_signed no_authorization "
		     "authorization_replayed authorization_denied authorization_right_invalid check_unavailable "
		     "wrong_channel ") == 0);
	CHECK(strcmp(NTFSMAC_CTL_GATE_LIST(X2),
		     "invalid_input no_entry probe_not_clean mounted_rw live_session probe_not_dirty_flag "
		     "log_not_clean hiberfile flags mounted peer confirmation probe_not_mirror_split "
		     "earlier_finding ") == 0);
	CHECK(strcmp(NTFSMAC_CTL_STATUS_LIST(X2), "not_implemented invalid_argument wrong_state busy io_error timeout "
						  "denied over_limit ") == 0);
	CHECK(strcmp(NTFSMAC_CTL_STATUS_UNKNOWN, "unknown") == 0);
	CHECK(strcmp(NTFSMAC_CTL_WARNING_LIST(X1), "write_error lost_flush journal_entry unreadable ") == 0);
#undef X1
#undef X2
#define X(member, word, cmd) #member ":" word ":" #cmd " "
	CHECK(strcmp(NTFSMAC_CTL_OP_WORD_LIST(X),
		     "REASON:no_volume:STATUS REASON:no_volume:MOUNT REASON:no_volume:UNMOUNT "
		     "REASON:no_volume:JOURNAL_CLEAR REASON:no_volume:REPAIR REASON:journal_busy:STATUS "
		     "REASON:stopping:MOUNT REASON:stopping:UNMOUNT REASON:not_ntfs:MOUNT REASON:wrong_state:MOUNT "
		     "REASON:wrong_state:UNMOUNT REASON:unmount_running:MOUNT REASON:unmount_running:UNMOUNT "
		     "REASON:disk_changed:MOUNT REASON:disk_changed:UNMOUNT "
		     "REASON:passive_mode:MOUNT REASON:device_busy:REPAIR REASON:probe_failed:JOURNAL_CLEAR "
		     "REASON:probe_failed:REPAIR REASON:entry_changed:JOURNAL_CLEAR REASON:journal:JOURNAL_CLEAR "
		     "REASON:volmark_refused:REPAIR REASON:binding:REPAIR REASON:volmark_failed:REPAIR "
		     "STATUS:busy:UNMOUNT ") == 0);
#undef X
	CHECK(strcmp(NTFSMAC_CTL_WARNING_NONE " " NTFSMAC_CTL_NAME_CHECK_TIMED_OUT " " NTFSMAC_CTL_REASON_NO_CONSOLE_USER,
		     "none timed_out no_console_user") == 0);
}

int main(void)
{
	test_valid();
	test_bad_json();
	test_fields();
	test_serial();
	test_bsd();
	test_escapes();
	test_control();
	test_names();
	test_wire_words();
	if (g_failures != 0) {
		fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	return 0;
}

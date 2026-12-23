/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-CTL-XPC-01..04 (T-M4-14): the pure parts of the XPC door (src/daemon/ctl_xpc.c). A Mach
 * service cannot be started by a test, so the listener itself is covered in a guest
 * (tests/integration/daemon/journal_vm.sh); here:
 *   01 request validation: one message is one line within the size limit, with no line end and no NUL
 *   02 the replies that the door writes itself, through the functions of the socket
 *   03 the listener refuses to start without what it needs
 *   04 the peer is built from the audit token of the message (macOS only)
 */
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "check.h"
#include "fakes.h"

#define JC "{\"cmd\":\"journal_clear\",\"bsd\":\"disk3s2\",\"confirm_label\":\"My Disk\"," \
	"\"confirm_serial\":\"0A1B2C3D\""

static ntfsmac_ctl_parse_result chk(const char *line)
{
	return ntfsmac_xpc_check_request(line, strlen(line));
}

/*
 * 01, 02: what the door itself looks at and answers. Which commands it serves and the grammar are the work of
 * ntfsmac_ctl_handle_line_env(), after the peer check: U-CTL-HANDLE-05 and U-CTL-HANDLE-07.
 */
static void test_validation(void)
{
	char big[NTFSMAC_CTL_LINE_MAX + 100];
	char line[256];
	char reply[NTFSMAC_CTL_REPLY_MIN];

	CHECK_EQ_INT(chk(JC "}"), NTFSMAC_CTL_PARSE_OK);

	/* one message, one request: no line end, although the parser takes one as white space, no NUL */
	snprintf(line, sizeof line, "%s}\n", JC);
	CHECK_EQ_INT(chk(line), NTFSMAC_CTL_PARSE_BAD_JSON);
	{
		ntfsmac_ctl_request req;

		CHECK_EQ_INT(ntfsmac_ctl_parse_request(line, strlen(line), &req), NTFSMAC_CTL_PARSE_OK);
	}
	snprintf(line, sizeof line, "%s}\r", JC);
	CHECK_EQ_INT(chk(line), NTFSMAC_CTL_PARSE_BAD_JSON);
	snprintf(line, sizeof line, "%s}\n{\"cmd\":\"list\"}", JC);
	CHECK_EQ_INT(chk(line), NTFSMAC_CTL_PARSE_BAD_JSON);
	snprintf(line, sizeof line, "%s}", JC);
	CHECK_EQ_INT(ntfsmac_xpc_check_request(line, strlen(line) + 1), NTFSMAC_CTL_PARSE_BAD_JSON); /* NUL counted */

	/* the size limit is the socket's */
	memset(big, ' ', sizeof big);
	memcpy(big, JC "}", strlen(JC "}"));
	CHECK_EQ_INT(ntfsmac_xpc_check_request(big, NTFSMAC_CTL_LINE_MAX + 1), NTFSMAC_CTL_PARSE_TOO_LONG);
	CHECK_EQ_INT(ntfsmac_xpc_check_request(big, NTFSMAC_CTL_LINE_MAX), NTFSMAC_CTL_PARSE_OK);

	/* a message without the string */
	CHECK_EQ_INT(ntfsmac_xpc_check_request(NULL, 0), NTFSMAC_CTL_PARSE_BAD_FIELD);

	/* the reply lines of these three and of a sender that cannot be read */
	ntfsmac_ctl_put_parse_error(reply, sizeof reply, NTFSMAC_CTL_PARSE_BAD_JSON);
	CHECK(strcmp(reply, "{\"ok\":false,\"error\":\"bad_json\"}") == 0);
	ntfsmac_ctl_put_parse_error(reply, sizeof reply, NTFSMAC_CTL_PARSE_TOO_LONG);
	CHECK(strcmp(reply, "{\"ok\":false,\"error\":\"line_too_long\"}") == 0);
	ntfsmac_ctl_put_parse_error(reply, sizeof reply, NTFSMAC_CTL_PARSE_BAD_FIELD);
	CHECK(strcmp(reply, "{\"ok\":false,\"error\":\"bad_field\"}") == 0);
	ntfsmac_ctl_put_error(reply, sizeof reply, NTFSMAC_CTL_ERR_DENIED,
			      (int)NTFSMAC_CTL_REFUSE_CHECK_UNAVAILABLE);
	CHECK(strcmp(reply, "{\"ok\":false,\"error\":\"denied\",\"reason\":\"check_unavailable\"}") == 0);
}

static void test_start(void)
{
	fake_sys_state s;
	ntfsmac_ctl_sys sys;
	ntfsmac_ctl_replay replay;
	ntfsmac_ctl_env env;
	ntfsmac_ctl_ops ops = fake_ops();
	fake_ops_state o;
	ntfsmac_xpc *x = (ntfsmac_xpc *)1;
	ntfsmac_dmn_status st;

	memset(&o, 0, sizeof o);
	fake_sys_init(&s, &sys);
	ntfsmac_ctl_replay_init(&replay);
	memset(&env, 0, sizeof env);
	env.sys = &sys;
	env.replay = &replay;
	CHECK_EQ_INT(ntfsmac_xpc_start(NULL, &ops, &o, &env, &x), NTFSMAC_DMN_E_INVAL);
	CHECK(x == NULL);
	CHECK_EQ_INT(ntfsmac_xpc_start("org.example.test", NULL, &o, &env, &x), NTFSMAC_DMN_E_INVAL);
	CHECK_EQ_INT(ntfsmac_xpc_start("org.example.test", &ops, &o, NULL, &x), NTFSMAC_DMN_E_INVAL);
	CHECK_EQ_INT(ntfsmac_xpc_start("org.example.test", &ops, &o, &env, NULL), NTFSMAC_DMN_E_INVAL);
	/*
	 * Without a readable code requirement (the fake has none) the service does not start: the
	 * identity check of the connection is part of the decision. Off macOS there is no service.
	 */
	st = ntfsmac_xpc_start("org.example.test", &ops, &o, &env, &x);
#if defined(__APPLE__)
	CHECK_EQ_INT(st, NTFSMAC_DMN_E_DENIED);
#else
	CHECK_EQ_INT(st, NTFSMAC_DMN_E_NOTIMPL);
#endif
	CHECK(x == NULL);
	ntfsmac_xpc_stop(NULL);
}

static void test_peer_from_token(void)
{
#if defined(__APPLE__)
	const ntfsmac_ctl_sys *sys = ntfsmac_ctl_sys_default();
	uint32_t tok[8];
	ntfsmac_ctl_peer p;

	CHECK(sys->peer_from_token != NULL && sys->requirement != NULL);
	/* audit_token_t: word 1 is the effective uid, word 5 the pid */
	memset(tok, 0, sizeof tok);
	tok[1] = (uint32_t)geteuid();
	tok[5] = (uint32_t)getpid();
	CHECK_EQ_INT(sys->peer_from_token(sys->ctx, tok, &p), 0);
	CHECK(p.uid == geteuid() && p.pid == getpid() && p.has_audit_token);
	CHECK(memcmp(p.audit_token, tok, sizeof tok) == 0);
	/* the identity comes from the token and from nothing else: another uid is another peer */
	tok[1] = 12345u;
	CHECK_EQ_INT(sys->peer_from_token(sys->ctx, tok, &p), 0);
	CHECK_EQ_INT(p.uid, 12345);
	CHECK(!p.console_user || p.uid == 12345);
	/* no pid: no peer */
	tok[5] = 0;
	CHECK(sys->peer_from_token(sys->ctx, tok, &p) != 0);
#else
	const ntfsmac_ctl_sys *sys = ntfsmac_ctl_sys_default();
	uint32_t tok[8] = {0};
	ntfsmac_ctl_peer p;

	CHECK(sys->peer_from_token(sys->ctx, tok, &p) != 0); /* fails closed off macOS */
	CHECK(!sys->requirement(sys->ctx, (char[8]){0}, 8));
#endif
}

int main(void)
{
	test_validation();
	test_start();
	test_peer_from_token();
	if (g_failures != 0) {
		fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	return 0;
}

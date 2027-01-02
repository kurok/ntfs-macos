/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * `ntfsmac doctor` and `ntfsmac setup-check` (T-M7-180, ADR-031): the setup conditions of setup_check.h, for a person
 * and for a script.
 */
#include <string.h>

#include "cli.h"

/* Ask the daemon and answer every condition. The reply, or NULL with a text in `why`. */
static const char *ask(const ntfsmac_cli_ctx *ctx, char *reply, size_t cap, char *why, size_t why_cap,
		       ntfsmac_setup_result *out)
{
	ntfsmac_setup_env env;
	ntfsmac_cli_req req;
	const char *got;

	memset(&env, 0, sizeof env);
	if (ctx->hooks != NULL && ctx->hooks->setup_env != NULL)
		env = *ctx->hooks->setup_env;
	env.socket_path = ctx->socket_path; /* the one that was asked */

	ntfsmac_cli_req_begin(&req, NTFSMAC_CTL_CMD_DOCTOR);
	ntfsmac_cli_req_end(&req);
	got = ntfsmac_cli_exchange(ctx->socket_path, req.buf, NTFSMAC_CLI_SOCKET_TIMEOUT_MS, reply, cap, why,
				   why_cap) == 0 ? reply : NULL;
	ntfsmac_setup_check(&env, got, out);
	return got;
}

int ntfsmac_cli_cmd_doctor(const ntfsmac_cli_ctx *ctx)
{
	char reply[NTFSMAC_CTL_REPLY_MAX];
	char why[256]; /* the longest text of client.c fits */
	ntfsmac_setup_result setup[NTFSMAC_SETUP_COUNT];
	ntfsmac_cli_ctx with = *ctx;
	int rc = NTFSMAC_CLI_EXIT_UNAVAILABLE;

	if (ask(ctx, reply, sizeof reply, why, sizeof why, setup) != NULL) {
		with.setup = setup;
		rc = ntfsmac_cli_render(&with, NTFSMAC_CTL_CMD_DOCTOR, reply);
	} else {
		fprintf(ctx->err, "ntfsmac: %s.\n", why);
	}
	ntfsmac_cli_print_setup(ctx->out, setup);
	return rc;
}

int ntfsmac_cli_cmd_setup_check(const ntfsmac_cli_ctx *ctx)
{
	char reply[NTFSMAC_CTL_REPLY_MAX];
	char why[256];
	ntfsmac_setup_result setup[NTFSMAC_SETUP_COUNT];
	int rc = NTFSMAC_CLI_EXIT_OK;
	size_t i;

	(void)ask(ctx, reply, sizeof reply, why, sizeof why, setup); /* without an answer: service_running says it */
	for (i = 0; i < NTFSMAC_SETUP_COUNT; i++) {
		fprintf(ctx->out, "%s %s%s%s\n", ntfsmac_setup_name((ntfsmac_setup_cond)i),
			ntfsmac_setup_answer_name(setup[i].answer), setup[i].cause[0] != '\0' ? " " : "", setup[i].cause);
		if (setup[i].answer != NTFSMAC_SETUP_YES)
			rc = NTFSMAC_CLI_EXIT_FAILED;
	}
	return rc;
}

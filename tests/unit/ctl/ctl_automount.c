/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-CTL-AUT-01..03 (T-M7-186): `ntfsmac automount` on a temporary directory, with a fake daemon and no launchctl.
 *   01 the setting that is shown is the one that the daemon tells; anything else is a failure
 *   02 a change: the file, its mode, one new start; the daemon's own reader accepts it
 *   03 refused, with nothing written and no new start: no root, a volume in use, no daemon, a directory that others
 *      can write to, a wrong word
 */
#include "../daemon_conflict/tmpdir.h"

#include <sys/stat.h>

#include "check.h"
#include "cli.h"
#include "fakes.h"
#include "internal.h"

static char g_base[PATH_MAX], g_dir[PATH_MAX], g_sock[PATH_MAX], g_file[PATH_MAX], g_txt[4096];
static int g_root = 1, g_restarts, g_restart_rc;

static int is_root(void) { return g_root; }
static fake_ops_state g_ops;
static const char *g_after = "{\"ok\":true,\"automount\":\"ro\",\"volumes\":[]}"; /* what the daemon tells after its new start */
static int restart(void)
{
	g_restarts++;
	fake_sync();
	g_ops.reply = g_after;
	fake_sync();
	return g_restart_rc;
}

static int run(const char *word)
{
	ntfsmac_cli_priv_hooks h = {.is_root = is_root, .state_dir = g_dir, .restart = restart};
	FILE *f = tmpfile();
	ntfsmac_cli_ctx ctx = {.socket_path = g_sock, .out = f, .err = f, .hooks = &h};
	char w[16], *argv[] = {w};
	size_t n;
	int rc;

	REQUIRE(f != NULL);
	snprintf(w, sizeof w, "%s", word != NULL ? word : "");
	rc = ntfsmac_cli_cmd_automount(&ctx, word != NULL ? 1 : 0, argv);
	rewind(f);
	n = fread(g_txt, 1, sizeof g_txt - 1, f);
	g_txt[n] = '\0';
	fclose(f);
	return rc;
}

static bool absent(void)
{
	struct stat st;

	return lstat(g_file, &st) != 0 && errno == ENOENT;
}

int main(void)
{
	char usage_prog[] = "ntfsmac", cmd[] = "automount", bad[] = "off", ro_word[] = "ro", opt[] = "--socket", none[] = "/nowhere";
	char *wrong[] = {usage_prog, cmd, bad, NULL}, *other[] = {usage_prog, opt, none, cmd, ro_word, NULL};
	fake_sys_state s;
	ntfsmac_ctl_sys sys;
	ntfsmac_ctl_replay replay;
	ntfsmac_ctl_env env;
	ntfsmac_ctl_ops ops = fake_ops();
	ntfsmac_ctl *ctl = NULL;
	const char *why;
	struct stat st;
	bool ro = false;
	static const char *const busy[] = {
		"{\"ok\":true,\"volumes\":[{\"bsd\":\"disk4s1\",\"state\":\"Mounted\",\"mount\":\"rw\"}]}",
		("{\"ok\":true,\"volumes\":[{\"bsd\":\"disk4s1\",\"state\":\"Failed\",\"mount\":\"none\"},"
		 "{\"bsd\":\"disk5s1\",\"state\":\"Unmounting\",\"mount\":\"none\"}]}"),
		"{\"ok\":false,\"error\":\"internal\"}"};
	static const struct { const char *reply, *mode; } told[] = {
		{"{\"ok\":true,\"automount\":\"ro\",\"volumes\":[]}", "ro\n"},
		{"{\"ok\":true,\"volumes\":[]}", NULL}, /* an older daemon */
		{"{\"ok\":true,\"automount\":\"never\",\"volumes\":[]}", NULL},
		{"{\"ok\":true,\"automount\":\"auto\",\"volumes\":[]}", "auto\n"}};

	tmp_make(g_base, sizeof g_base);
	tmp_mkdir(g_base, "state");
	PATHF(g_dir, "%s/state", g_base);
	REQUIRE(chmod(g_dir, 0755) == 0);
	PATHF(g_sock, "%s/s", g_dir);
	PATHF(g_file, "%s/automount-mode", g_dir);

	/* 03 no daemon */
	CHECK_EQ_INT(run("ro"), NTFSMAC_CLI_EXIT_UNAVAILABLE);
	CHECK(strstr(g_txt, "Nothing was changed.") != NULL && absent());
	CHECK_EQ_INT(run(NULL), NTFSMAC_CLI_EXIT_UNAVAILABLE);

	fake_sys_init(&s, &sys);
	ntfsmac_ctl_replay_init(&replay);
	memset(&env, 0, sizeof env);
	env.sys = &sys;
	env.replay = &replay;
	memset(&g_ops, 0, sizeof g_ops);
	g_ops.status = NTFSMAC_DMN_OK;
	g_ops.reply = busy[0];
	REQUIRE(ntfsmac_ctl_start_env(g_sock, &ops, &g_ops, &env, &ctl) == NTFSMAC_DMN_OK);
	for (size_t i = 0; i < sizeof busy / sizeof busy[0]; i++) {
		fake_sync();
		g_ops.reply = busy[i];
		fake_sync();
		CHECK_EQ_INT(run("ro"), NTFSMAC_CLI_EXIT_FAILED);
		CHECK(strstr(g_txt, "in use") != NULL && absent());
	}
	fake_sync();
	g_ops.reply = "{\"ok\":true,\"volumes\":[{\"bsd\":\"disk4s1\",\"state\":\"Appeared\",\"mount\":\"none\"}]}";
	fake_sync();
	g_root = 0;
	CHECK_EQ_INT(run("ro"), NTFSMAC_CLI_EXIT_FAILED);
	CHECK(strstr(g_txt, "sudo") != NULL && absent());
	g_root = 1;
	REQUIRE(chmod(g_dir, 0777) == 0);
	CHECK_EQ_INT(run("ro"), NTFSMAC_CLI_EXIT_FAILED);
	CHECK(absent());
	REQUIRE(chmod(g_dir, 0755) == 0);
	CHECK_EQ_INT(ntfsmac_cli_main(3, wrong, stderr, stderr), NTFSMAC_CLI_EXIT_USAGE);
	CHECK_EQ_INT(ntfsmac_cli_main(5, other, stderr, stderr), NTFSMAC_CLI_EXIT_USAGE);
	CHECK_EQ_INT(g_restarts, 0);

	/* 01 and 02 */
	for (size_t i = 0; i < sizeof told / sizeof told[0]; i++) {
		fake_sync();
		g_ops.reply = told[i].reply;
		fake_sync();
		CHECK_EQ_INT(run(NULL), told[i].mode != NULL ? NTFSMAC_CLI_EXIT_OK : NTFSMAC_CLI_EXIT_FAILED);
		CHECK(told[i].mode == NULL || strcmp(g_txt, told[i].mode) == 0);
	}
	(void)umask(077);
	CHECK_EQ_INT(run("ro"), NTFSMAC_CLI_EXIT_OK);
	CHECK_EQ_INT(g_restarts, 1);
	REQUIRE(lstat(g_file, &st) == 0);
	CHECK(S_ISREG(st.st_mode) && (st.st_mode & 07777) == 0644);
	CHECK(ntfsmac_cfg_automount_read(g_file, getuid(), &ro, &why) == NTFSMAC_CFG_OK && ro);
	/* a link at the place of the new file, or of the setting, is replaced and not followed */
	REQUIRE(unlink(g_file) == 0 && symlink("/nowhere/x", g_file) == 0);
	tmp_write(g_dir, "automount-mode.new", "left by a run that was stopped");
	CHECK_EQ_INT(run("auto"), NTFSMAC_CLI_EXIT_FAILED); /* saved, but an option of the daemon wins */
	CHECK(strstr(g_txt, "uses another one") != NULL);
	g_after = told[3].reply;
	CHECK_EQ_INT(run("auto"), NTFSMAC_CLI_EXIT_OK);
	CHECK(ntfsmac_cfg_automount_read(g_file, getuid(), &ro, &why) == NTFSMAC_CFG_OK && !ro);
	g_restart_rc = -1;
	CHECK_EQ_INT(run("auto"), NTFSMAC_CLI_EXIT_FAILED);
	CHECK(strstr(g_txt, "was saved") != NULL);
	CHECK_EQ_INT(g_restarts, 4);
	ntfsmac_ctl_stop(ctl);
	tmp_rmrf(g_base);
	if (g_failures != 0) {
		fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	return 0;
}

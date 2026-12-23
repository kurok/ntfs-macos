/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-DMN-ST-01..02: two small pieces found by the first VM run of T-M4-08.
 * U-DMN-ST-03: the instance lock (T-M7-35): one daemon per machine.
 *  - ntfsmac_fd_reset_flags(): clears the flags a child could set on the shared open file, and
 *    does not call F_SETFL when nothing is set (a disk device node answers ENOTTY to it).
 *  - ntfsmac_spawn_exec_as(): the `--exec-as UID GID PROGRAM ARGS` step of the worker's start;
 *    only its refusals can run here (the success path execs, and needs root).
 * U-DMN-ST-04 (T-M7-116): the environment that step gives the program.
 * U-DMN-ST-05 (T-M7-116): the `launchctl asuser` command that starts the step.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "check.h"
#include "internal.h"
#include "spawn_config.h"

static void test_reset_flags(void)
{
	char tmpl[] = "/tmp/startup_test.XXXXXX";
	int fd = mkstemp(tmpl);
	int fl;

	CHECK(fd >= 0);
	if (fd < 0)
		return;
	(void)unlink(tmpl);
	CHECK_EQ_INT(ntfsmac_fd_reset_flags(fd), 0); /* nothing set */
	CHECK(fcntl(fd, F_SETFL, O_NONBLOCK | O_APPEND) == 0);
	fl = fcntl(fd, F_GETFL);
	CHECK((fl & (O_NONBLOCK | O_APPEND)) == (O_NONBLOCK | O_APPEND));
	CHECK_EQ_INT(ntfsmac_fd_reset_flags(fd), 0);
	fl = fcntl(fd, F_GETFL);
	CHECK((fl & (O_NONBLOCK | O_APPEND | O_ASYNC)) == 0);
	CHECK((fl & O_ACCMODE) == O_RDWR); /* the access mode stays */
	close(fd);
	CHECK(ntfsmac_fd_reset_flags(-1) < 0);
}

static void test_exec_as(void)
{
	char *ok[] = {"ntfsmacd", (char *)NTFSMAC_EXEC_AS_FLAG, "501", "20", "/usr/bin/true", NULL};
	char *few[] = {"ntfsmacd", (char *)NTFSMAC_EXEC_AS_FLAG, "501", "20", NULL};
	char *root[] = {"ntfsmacd", (char *)NTFSMAC_EXEC_AS_FLAG, "0", "20", "/usr/bin/true", NULL};
	char *junk[] = {"ntfsmacd", (char *)NTFSMAC_EXEC_AS_FLAG, "5x1", "20", "/usr/bin/true", NULL};
	char *empty[] = {"ntfsmacd", (char *)NTFSMAC_EXEC_AS_FLAG, "", "20", "/usr/bin/true", NULL};
	char *rel[] = {"ntfsmacd", (char *)NTFSMAC_EXEC_AS_FLAG, "501", "20", "true", NULL};
	char *flag[] = {"ntfsmacd", (char *)"--other", "501", "20", "/usr/bin/true", NULL};
	char *gid0[] = {"ntfsmacd", (char *)NTFSMAC_EXEC_AS_FLAG, "501", "0", "/usr/bin/true", NULL};
	char *big[] = {"ntfsmacd", (char *)NTFSMAC_EXEC_AS_FLAG, "99999999999", "20", "/usr/bin/true", NULL};

	CHECK_EQ_INT(ntfsmac_spawn_exec_as(4, few), 2);
	CHECK_EQ_INT(ntfsmac_spawn_exec_as(5, root), 2);
	CHECK_EQ_INT(ntfsmac_spawn_exec_as(5, junk), 2);
	CHECK_EQ_INT(ntfsmac_spawn_exec_as(5, empty), 2);
	CHECK_EQ_INT(ntfsmac_spawn_exec_as(5, rel), 2);
	CHECK_EQ_INT(ntfsmac_spawn_exec_as(5, flag), 2);
	CHECK_EQ_INT(ntfsmac_spawn_exec_as(5, big), 2);
	CHECK_EQ_INT(ntfsmac_spawn_exec_as(5, gid0), 2);
	if (geteuid() != 0)
		CHECK_EQ_INT(ntfsmac_spawn_exec_as(5, ok), 126); /* not root: refused before any exec */
	else
		printf("SKIP: startup exec_as refusal before exec: runs only when not root\n");
}

/*
 * U-DMN-ST-04: the program gets PATH with the fixed value and the number of the session channel, and
 * nothing else of what launchctl or the daemon had. `want` is the second variable, NULL for none.
 */
static void test_exec_env(void)
{
	static const struct {
		char *old[6];
		const char *want;
	} t[] = {
		{ { NULL }, NULL },
		{ { "PATH=/evil", "HOME=/var/root", "DYLD_INSERT_LIBRARIES=/x", "XPC_FLAGS=0x0", NULL }, NULL },
		{ { "PATH=/evil", "NTFSMAC_ERRFD=7", "HOME=/var/root", NULL }, "NTFSMAC_ERRFD=7" },
		{ { "NTFSMAC_ERRFD=1234", NULL }, "NTFSMAC_ERRFD=1234" },
		{ { "NTFSMAC_ERRFD=", NULL }, NULL },
		{ { "NTFSMAC_ERRFD=7x", NULL }, NULL },
		{ { "NTFSMAC_ERRFD=-7", NULL }, NULL },
		{ { "NTFSMAC_ERRFD=12345", NULL }, NULL },
		{ { "NTFSMAC_ERRFD", "XNTFSMAC_ERRFD=7", "NTFSMAC_ERRFDX=7", NULL }, NULL },
		/* the first valid one */
		{ { "NTFSMAC_ERRFD=x", "NTFSMAC_ERRFD=8", "NTFSMAC_ERRFD=9", NULL }, "NTFSMAC_ERRFD=8" },
		/* the test seam that delays the program is for the step itself */
		{ { "NTFSMAC_ERRFD=7", "NTFSMAC_TEST_WORKER_DELAY_S=5", NULL }, "NTFSMAC_ERRFD=7" },
	};
	char *env[NTFSMAC_EXEC_AS_ENV_MAX];
	size_t i;

	for (i = 0; i < sizeof t / sizeof t[0]; i++) {
		size_t n = 0;

		memset(env, 0xff, sizeof env); /* a missing NULL at the end is seen */
		ntfsmac_spawn_exec_as_env(t[i].old, env);
		while (n < NTFSMAC_EXEC_AS_ENV_MAX && env[n] != NULL)
			n++;
		if (n != (t[i].want != NULL ? 2u : 1u) || strcmp(env[0], "PATH=/usr/bin:/bin") != 0 ||
		    (t[i].want != NULL && strcmp(env[1], t[i].want) != 0)) {
			fprintf(stderr, "FAIL U-DMN-ST-04: case %zu: %zu variables\n", i, n);
			g_failures++;
		}
	}
	ntfsmac_spawn_exec_as_env(NULL, env);
	CHECK(strcmp(env[0], "PATH=/usr/bin:/bin") == 0 && env[1] == NULL);
}

/* U-DMN-ST-05: the exact command, the longest vector that fits, and one word more. */
static void test_session_wrap(void)
{
	char *argv[NTFSMAC_SESSION_ARGV_MAX + 2] = { "/usr/bin/sandbox-exec", "-p", "(version 1)", "/x/worker", NULL };
	ntfsmac_session_wrap w;
#if defined(__APPLE__)
	const char *want[] = { "/bin/launchctl", "asuser", "501", NULL /* this program */, "--exec-as", "501", "20",
			       "/usr/bin/sandbox-exec", "-p", "(version 1)", "/x/worker" };
	const size_t nwant = sizeof want / sizeof want[0], room = NTFSMAC_SESSION_ARGV_MAX - 1u - 8u;
	size_t i;

	CHECK(ntfsmac_spawn_session_wrap(501, 20, argv[0], argv, &w));
	for (i = 0; i < nwant; i++) {
		CHECK(w.argv[i] != NULL);
		if (w.argv[i] == NULL)
			return;
		if (want[i] != NULL)
			CHECK(strcmp(w.argv[i], want[i]) == 0);
	}
	CHECK(w.argv[nwant] == NULL);
	CHECK(w.argv[3][0] == '/' && strstr(w.argv[3], "startup_test") != NULL && access(w.argv[3], X_OK) == 0);

	/* argv[0] is replaced by the path; `room` more words fit after the 8 of the command */
	for (i = 1; i <= room; i++)
		argv[i] = "a";
	argv[room + 1u] = NULL;
	CHECK(ntfsmac_spawn_session_wrap(501, 20, argv[0], argv, &w));
	CHECK(w.argv[NTFSMAC_SESSION_ARGV_MAX - 2] != NULL && w.argv[NTFSMAC_SESSION_ARGV_MAX - 1] == NULL);
	argv[room + 1u] = "b";
	argv[room + 2u] = NULL;
	CHECK(!ntfsmac_spawn_session_wrap(501, 20, argv[0], argv, &w));
#else
	CHECK(!ntfsmac_spawn_session_wrap(501, 20, argv[0], argv, &w)); /* no launchctl */
#endif
}

/* The lock as a second daemon sees it: in a forked child, which exits with the status number. */
static int child_lock(const char *path)
{
	pid_t pid = fork();
	int ws = 0;

	if (pid == 0) {
		int fd;

		_exit((int)ntfsmac_instance_lock(path, &fd));
	}
	if (pid < 0 || waitpid(pid, &ws, 0) != pid || !WIFEXITED(ws))
		return -1;
	return WEXITSTATUS(ws);
}

static void test_instance_lock(void)
{
	char dir[] = "/tmp/startup_lock.XXXXXX";
	char lock[128], link_path[128], hard[128], out[64];
	struct stat st;
	int fd = -1, fd2 = -1;

	CHECK(mkdtemp(dir) != NULL);
	snprintf(lock, sizeof lock, "%s/%s", dir, NTFSMAC_INSTANCE_LOCK_NAME);
	snprintf(link_path, sizeof link_path, "%s/link.lock", dir);
	snprintf(hard, sizeof hard, "%s/hard.lock", dir);

	/* the place: next to the journal directory, never in /var/run */
	CHECK(ntfsmac_instance_lock_path(NTFSMAC_JOURNAL_DEFAULT_DIR, out, sizeof out));
	CHECK(strcmp(out, "/var/db/ntfs-macos/ntfsmacd.lock") == 0);
	CHECK(ntfsmac_instance_lock_path("/tmp/x/journal/", out, sizeof out));
	CHECK(strcmp(out, "/tmp/x/ntfsmacd.lock") == 0);
	CHECK(ntfsmac_instance_lock_path("/journal", out, sizeof out));
	CHECK(strcmp(out, "/ntfsmacd.lock") == 0);
	CHECK(!ntfsmac_instance_lock_path("journal", out, sizeof out));
	CHECK(!ntfsmac_instance_lock_path("/a/journal", out, 8));

	/* the first holder wins; a second process is told another daemon runs */
	CHECK_EQ_INT(ntfsmac_instance_lock(lock, &fd), NTFSMAC_DMN_OK);
	CHECK(fd >= 0);
	CHECK(stat(lock, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0777) == 0600);
	CHECK_EQ_INT(child_lock(lock), NTFSMAC_DMN_E_BUSY);
	/* a second open() in the same process conflicts too (two servers in one test) */
	CHECK_EQ_INT(ntfsmac_instance_lock(lock, &fd2), NTFSMAC_DMN_E_BUSY);
	CHECK_EQ_INT(fd2, -1);
	/* the lock goes with the descriptor; the file stays and is taken again */
	close(fd);
	CHECK(stat(lock, &st) == 0);
	CHECK_EQ_INT(child_lock(lock), NTFSMAC_DMN_OK);

	/* a symbolic link at the path is refused, and its target is not created */
	CHECK(symlink(lock, link_path) == 0);
	CHECK(ntfsmac_instance_lock(link_path, &fd2) != NTFSMAC_DMN_OK);
	CHECK_EQ_INT(fd2, -1);
	CHECK(symlink("nowhere", hard) == 0);
	CHECK(ntfsmac_instance_lock(hard, &fd2) != NTFSMAC_DMN_OK);
	CHECK(lstat(hard, &st) == 0 && S_ISLNK(st.st_mode));
	(void)unlink(hard);
	/* a file with a second name may be someone else's: refused */
	CHECK(link(lock, hard) == 0);
	CHECK_EQ_INT(ntfsmac_instance_lock(lock, &fd2), NTFSMAC_DMN_E_DENIED);
	CHECK_EQ_INT(fd2, -1);
	CHECK(ntfsmac_instance_lock(NULL, &fd2) == NTFSMAC_DMN_E_INVAL);

	(void)unlink(hard);
	(void)unlink(link_path);
	(void)unlink(lock);
	(void)rmdir(dir);
}

int main(void)
{
	test_reset_flags();
	test_exec_as();
	test_exec_env();
	test_session_wrap();
	test_instance_lock();
	if (g_failures != 0) {
		fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	return 0;
}

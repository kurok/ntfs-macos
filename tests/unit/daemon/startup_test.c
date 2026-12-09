/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-DMN-ST-01..02: two small pieces found by the first VM run of T-M4-08.
 * U-DMN-ST-03: the instance lock (T-M7-35): one daemon per machine.
 *  - ntfsmac_fd_reset_flags(): clears the flags a child could set on the shared open file, and
 *    does not call F_SETFL when nothing is set (a disk device node answers ENOTTY to it).
 *  - ntfsmac_spawn_exec_as(): the `--exec-as UID GID PROGRAM ARGS` step of the worker's start;
 *    only its refusals can run here (the success path execs, and needs root).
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
	test_instance_lock();
	if (g_failures != 0) {
		fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	return 0;
}

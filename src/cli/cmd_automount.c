/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * `ntfsmac automount [auto | ro]` (T-M7-186, ADR-033): show or change how an attached volume is mounted. The setting is
 * the root-only file of src/daemon/config.c, which the daemon reads when it starts. So a change also starts the daemon
 * again, and it is refused while a volume is in use: the restart would unmount it.
 */
#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "cli.h"
#include "internal.h"
#include "json.h"

extern char **environ;

#define TMP_NAME "automount-mode.new"

/* Write `mode` into DIR/automount-mode: a new file that takes the place of the old one. 0 or an errno. */
static int write_mode(const char *dir, const char *mode)
{
	char text[NTFSMAC_CFG_AUTOMOUNT_MAX];
	int n = snprintf(text, sizeof text, "%s\n", mode);
	int d, f, err = 0;

	d = open(dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (d < 0)
		return errno;
	if (unlinkat(d, TMP_NAME, 0) != 0 && errno != ENOENT)
		err = errno;
	f = err != 0 ? -1 : openat(d, TMP_NAME, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
	if (f < 0) {
		err = err != 0 ? err : errno;
		close(d);
		return err;
	}
	if (write(f, text, (size_t)n) != n)
		err = errno != 0 ? errno : EIO;
	if (err == 0 && (fchmod(f, 0644) != 0 || fsync(f) != 0))
		err = errno;
	if (close(f) != 0 && err == 0)
		err = errno;
	if (err == 0 && renameat(d, TMP_NAME, d, "automount-mode") != 0)
		err = errno;
	if (err != 0)
		(void)unlinkat(d, TMP_NAME, 0);
	else
		(void)fsync(d);
	close(d);
	return err;
}

/* 0 when launchd has started the daemon again. */
static int restart_service(void)
{
	char *const argv[] = {"/bin/launchctl", "kickstart", "-k", "system/org.ntfs-macos.ntfsmacd", NULL};
	pid_t pid;
	int st;

	if (posix_spawn(&pid, argv[0], NULL, NULL, argv, environ) != 0)
		return -1;
	while (waitpid(pid, &st, 0) < 0)
		if (errno != EINTR)
			return -1;
	return WIFEXITED(st) && WEXITSTATUS(st) == 0 ? 0 : -1;
}

/* Whether the reply to `list` shows a volume that a restart would disturb. A reply that cannot be read counts. */
static bool in_use(const char *reply)
{
	json_doc *doc = json_parse(reply, strlen(reply));
	const json_node *root = doc != NULL ? json_root(doc) : NULL;
	const json_node *vols = root != NULL ? json_member(root, "volumes") : NULL;
	bool used = vols == NULL || vols->type != JSON_ARRAY;

	for (const json_node *v = used ? NULL : vols->first; v != NULL && !used; v = v->next) {
		const char *mount = json_member_str(v, "mount");
		const char *state = json_member_str(v, "state");

		used = mount == NULL || state == NULL || strcmp(mount, "none") != 0 ||
		       (strcmp(state, "Appeared") != 0 && strcmp(state, "Failed") != 0);
	}
	json_free(doc);
	return used;
}

/* The mode that the daemon uses. The file is no answer: only root can read it, and the daemon reads it only when it starts. */
static int show(const ntfsmac_cli_ctx *ctx, const char *reply)
{
	json_doc *doc = json_parse(reply, strlen(reply));
	const json_node *root = doc != NULL ? json_root(doc) : NULL;
	const char *mode = root != NULL ? json_member_str(root, "automount") : NULL;
	bool known = mode != NULL && (strcmp(mode, "auto") == 0 || strcmp(mode, "ro") == 0);

	if (known)
		fprintf(ctx->out, "%s\n", mode);
	else
		fputs("ntfsmac: the daemon did not tell the setting.\n", ctx->err);
	json_free(doc);
	return known ? NTFSMAC_CLI_EXIT_OK : NTFSMAC_CLI_EXIT_FAILED;
}

int ntfsmac_cli_cmd_automount(const ntfsmac_cli_ctx *ctx, int argc, char **argv)
{
	const ntfsmac_cli_priv_hooks *h = ctx->hooks;
	const char *dir = h != NULL && h->state_dir != NULL ? h->state_dir : "/var/db/ntfs-macos";
	uid_t owner = h != NULL && h->state_dir != NULL ? getuid() : 0;
	char reply[NTFSMAC_CTL_REPLY_MAX], why[256], path[1024];
	ntfsmac_cli_req req;
	struct stat st;
	int err;

	if ((size_t)snprintf(path, sizeof path, "%s/automount-mode", dir) >= sizeof path)
		return NTFSMAC_CLI_EXIT_FAILED;
	if (argc > 0 && !(h != NULL && h->is_root != NULL ? h->is_root() : geteuid() == 0)) {
		fputs("ntfsmac: changing this setting needs administrator rights: run it with `sudo`.\n", ctx->err);
		return NTFSMAC_CLI_EXIT_FAILED;
	}
	ntfsmac_cli_req_begin(&req, NTFSMAC_CTL_CMD_LIST);
	ntfsmac_cli_req_end(&req);
	if (ntfsmac_cli_exchange(ctx->socket_path, req.buf, NTFSMAC_CLI_SOCKET_TIMEOUT_MS, reply, sizeof reply, why,
				 sizeof why) != 0) {
		fprintf(ctx->err, "ntfsmac: %s.%s\n", why, argc > 0 ? " Nothing was changed." : "");
		return NTFSMAC_CLI_EXIT_UNAVAILABLE;
	}
	if (argc == 0)
		return show(ctx, reply);
	if (in_use(reply)) {
		fputs("ntfsmac: an NTFS volume is in use. Eject it first, then try again. Nothing was changed.\n", ctx->err);
		return NTFSMAC_CLI_EXIT_FAILED;
	}
	err = lstat(dir, &st) != 0 ? errno : st.st_uid != owner || (st.st_mode & 022) != 0 ? EPERM : 0;
	if (err == 0)
		err = write_mode(dir, argv[0]);
	if (err != 0) {
		fprintf(ctx->err, "ntfsmac: the setting could not be written to %s: %s.\n", path, strerror(err));
		return NTFSMAC_CLI_EXIT_FAILED;
	}
	if ((h != NULL && h->restart != NULL ? h->restart() : restart_service()) != 0) {
		fputs("ntfsmac: the setting was saved, but the service could not be started again. Restart the Mac to use it.\n",
		      ctx->err);
		return NTFSMAC_CLI_EXIT_FAILED;
	}
	fputs(strcmp(argv[0], "ro") == 0 ? "NTFS volumes are now mounted read-only when they are attached.\n"
					 : "NTFS volumes are now mounted read/write when they are attached and it is safe.\n",
	      ctx->out);
	return NTFSMAC_CLI_EXIT_OK;
}

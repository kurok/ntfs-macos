/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Socket client of the CLI (T-M4-04): one request line, one reply line. */
#if !defined(__APPLE__)
#define _GNU_SOURCE /* struct ucred for SO_PEERCRED */
#endif
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <sys/ucred.h>
#endif

#include "cli.h"

#if defined(__APPLE__) && !defined(SOL_LOCAL)
#define SOL_LOCAL 0
#endif

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

/*
 * A busy daemon (T-M7-34): on macOS a connect to a socket whose accept queue is full fails at once
 * with ECONNREFUSED (Linux: EAGAIN for a non-blocking connect), as one to a file left over from a
 * crash does. While the socket file is there, the connect is tried again every
 * CONNECT_RETRY_STEP_MS for CONNECT_RETRY_MS, inside the caller's time.
 */
#define CONNECT_RETRY_MS 2000
#define CONNECT_RETRY_STEP_MS 100

static long long now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int fail(char *err_text, size_t err_cap, const char *msg)
{
	snprintf(err_text, err_cap, "%s", msg);
	return -1;
}

static bool wait_fd(int fd, short events, long long deadline)
{
	long long left = deadline - now_ms();
	struct pollfd p;
	int r;

	if (left <= 0)
		return false;
	p.fd = fd;
	p.events = events;
	p.revents = 0;
	do
		r = poll(&p, 1, (int)left);
	while (r < 0 && errno == EINTR);
	return r > 0;
}

/* One non-blocking connect. 0 with `*fd_out` connected; -1: no socket; else the errno. */
static int connect_once(const struct sockaddr_un *sa, long long deadline, int *fd_out)
{
	int fd = socket(AF_UNIX, SOCK_STREAM, 0);
	int e;

	*fd_out = -1;
	if (fd < 0)
		return -1;
	(void)fcntl(fd, F_SETFD, FD_CLOEXEC);
#if defined(SO_NOSIGPIPE)
	{
		int one = 1;

		(void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
	}
#endif
	/* Non-blocking before the connect: a full queue must not block the CLI (Linux). */
	(void)fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
	if (connect(fd, (const struct sockaddr *)sa, sizeof *sa) == 0) {
		*fd_out = fd;
		return 0;
	}
	e = errno;
	if (e == EINPROGRESS || e == EINTR) {
		socklen_t elen = sizeof e;

		if (!wait_fd(fd, POLLOUT, deadline))
			e = ETIMEDOUT;
		else if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &elen) != 0)
			e = errno;
		if (e == 0) {
			*fd_out = fd;
			return 0;
		}
	}
	close(fd);
	return e;
}

/* The uid the server on `fd` runs as (the kernel's record of its listen). 0 on success. */
static int server_uid_of(int fd, uid_t *uid)
{
#if defined(__APPLE__)
	struct xucred cred;
	socklen_t len = sizeof cred;

	if (getsockopt(fd, SOL_LOCAL, LOCAL_PEERCRED, &cred, &len) != 0 ||
	    cred.cr_version != XUCRED_VERSION)
		return -1;
	*uid = cred.cr_uid;
	return 0;
#elif defined(SO_PEERCRED)
	struct ucred cred;
	socklen_t len = sizeof cred;

	if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) != 0)
		return -1;
	*uid = cred.uid;
	return 0;
#else
	(void)fd;
	(void)uid;
	return -1; /* cannot tell: fail closed */
#endif
}

static bool is_socket_file(const char *path)
{
	struct stat st;

	return lstat(path, &st) == 0 && S_ISSOCK(st.st_mode);
}

int ntfsmac_cli_exchange(const char *socket_path, const char *line, int timeout_ms, char *reply,
			 size_t cap, char *err_text, size_t err_cap)
{
	long want = strcmp(socket_path, NTFSMAC_CTL_SOCKET_PATH) == 0 ? 0 : NTFSMAC_CLI_SERVER_ANY;

	return ntfsmac_cli_exchange_uid(socket_path, want, line, timeout_ms, reply, cap, err_text,
					err_cap);
}

int ntfsmac_cli_exchange_uid(const char *socket_path, long server_uid, const char *line,
			     int timeout_ms, char *reply, size_t cap, char *err_text, size_t err_cap)
{
	struct sockaddr_un sa;
	long long deadline = now_ms() + timeout_ms;
	long long retry_end = now_ms() + CONNECT_RETRY_MS;
	size_t len = strlen(line), sent = 0, have = 0;
	int fd, e;

	if (cap < 2)
		return fail(err_text, err_cap, "internal error: reply buffer too small");
	if (strlen(socket_path) >= sizeof sa.sun_path)
		return fail(err_text, err_cap, "the socket path is too long");
	memset(&sa, 0, sizeof sa);
	sa.sun_family = AF_UNIX;
	memcpy(sa.sun_path, socket_path, strlen(socket_path) + 1);
	if (retry_end > deadline)
		retry_end = deadline;
	for (;;) {
		bool busy;

		e = connect_once(&sa, deadline, &fd);
		if (e == 0)
			break;
		if (e < 0)
			return fail(err_text, err_cap, "cannot create a socket");
		/* a socket file that refuses: a full queue of a live daemon, or a crashed daemon's file */
		busy = (e == ECONNREFUSED || e == EAGAIN) && is_socket_file(socket_path);
		if (busy && now_ms() + CONNECT_RETRY_STEP_MS < retry_end) {
			(void)poll(NULL, 0, CONNECT_RETRY_STEP_MS);
			continue;
		}
		if (busy)
			return fail(err_text, err_cap,
				    "the ntfsmac daemon is busy or not running (its socket refused the "
				    "connection)");
		if (e == ENOENT || e == ECONNREFUSED)
			return fail(err_text, err_cap,
				    "the ntfsmac daemon is not running (cannot connect to its socket)");
		if (e == EACCES)
			return fail(err_text, err_cap,
				    "no permission to use the ntfsmac daemon socket");
		if (e == ETIMEDOUT)
			return fail(err_text, err_cap, "the daemon did not answer in time");
		return fail(err_text, err_cap, "cannot connect to the ntfsmac daemon");
	}
	/*
	 * Who answers (T-M7-36): on the built-in path only the daemon, which runs as root. Checked
	 * before the first byte is sent, so a socket that someone else put at the path gets nothing.
	 */
	if (server_uid != NTFSMAC_CLI_SERVER_ANY) {
		uid_t uid;

		if (server_uid_of(fd, &uid) != 0 || (long)uid != server_uid) {
			close(fd);
			return fail(err_text, err_cap,
				    "the socket is not the ntfsmac daemon's (the process that answers on it "
				    "does not run as root)");
		}
	}

	while (sent < len + 1) {
		const char *src = sent < len ? line + sent : "\n";
		size_t n = sent < len ? len - sent : 1;
		ssize_t w = send(fd, src, n, MSG_NOSIGNAL);

		if (w > 0) {
			sent += (size_t)w;
			continue;
		}
		if (w < 0 && errno == EINTR)
			continue;
		if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) &&
		    wait_fd(fd, POLLOUT, deadline))
			continue;
		close(fd);
		return fail(err_text, err_cap, "cannot send the request to the daemon");
	}

	for (;;) {
		char *nl = memchr(reply, '\n', have);
		ssize_t r;

		if (nl != NULL) {
			*nl = '\0';
			close(fd);
			return 0;
		}
		if (have + 1 >= cap) {
			close(fd);
			return fail(err_text, err_cap, "the daemon's reply is too long");
		}
		if (!wait_fd(fd, POLLIN, deadline)) {
			close(fd);
			return fail(err_text, err_cap, "the daemon did not answer in time");
		}
		r = recv(fd, reply + have, cap - 1 - have, 0);
		if (r < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
			continue;
		if (r <= 0) {
			close(fd);
			/* a refused peer, or an allowed one the busy daemon dropped (FIFO full, 5 s bound) */
			return fail(err_text, err_cap, "the daemon closed the connection without a reply: "
					    "it is busy (try again), or you may not use it (only the user "
					    "at the console or an administrator may use ntfsmac)");
		}
		have += (size_t)r;
	}
}

/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-CTL-SOCK-01..05: the socket server of ctl.c, on a temporary socket, with
 * a fake peer lookup and fake operations.
 *   01 start and stop: argument checks, mode 0660, stale socket, regular file kept
 *   02 framing: one reply per line, pipelining, last line without newline
 *   03 limits: oversize line, 8 requests per connection, idle client
 *   04 peer: unknown peer and refused peer are closed with no reply
 *   05 the real peer lookup on a socket pair (uid, pid, audit token, parent chain)
 *   06 a refused or silent peer costs almost nothing (closed at once; 1 s to the first byte)
 *   07 a socket with a live daemon behind it is never taken over
 *   07b not even when its accept queue is full: the instance lock decides, not a connect (T-M7-35);
 *       a bare listener with a really full queue: taken over only by the holder of the lock
 *   08 the definition of the right is checked at start and before each privileged request
 *   09 the stale-socket decision is pinned to the inode that was examined (pure function)
 *   10 bind_socket() uses it: a path replaced after socket_in_use() is left alone, start refused
 *   11 stop removes only the file its own bind() made; a replacement is left alone
 *   12 one connection holds the server thread for a bounded time (T-M7-14)
 *   13 a flood of refused peers that connect and close does not keep allowed clients out (T-M7-34)
 *   14 a busy serving thread does not make the kernel refuse clients: no ECONNREFUSED (T-M7-34)
 *   15 the socket's directory: a link, another owner or a group or other write bit refuses the
 *      start before a socket is made; it is made 0755 under umask 077 (and set to 0755 when it
 *      exists as 0700); a directory swapped for a link after the mkdir, or for another one after
 *      the bind, changes nothing outside it and refuses the start (T-M7-36)
 *   DIR-BIND the directory swapped for a link to a scratch directory right before the bind: the
 *      socket is bound in the directory that was checked, never behind the link, and the start
 *      is refused (T-M7-70)
 * Nothing here needs root, a signed client or an authorization.
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include "check.h"
#include "cli.h"
#include "fakes.h"

static char dir[128];
static char path[160];
static char lockpath[160]; /* the instance lock every server of these tests shares (T-M7-35) */

static void make_dir(void)
{
	const char *t = getenv("TMPDIR");

	snprintf(dir, sizeof dir, "%s%sntfsmac-ctl-XXXXXX", t != NULL ? t : "/tmp",
		 (t != NULL && t[strlen(t) - 1] == '/') ? "" : "/");
	if (mkdtemp(dir) == NULL) {
		perror("mkdtemp");
		exit(2);
	}
	snprintf(path, sizeof path, "%s/s", dir);
	snprintf(lockpath, sizeof lockpath, "%s/ntfsmacd.lock", dir);
}

static void remove_dir(void)
{
	unlink(path);
	unlink(lockpath);
	rmdir(dir);
}

static int dial(void)
{
	struct sockaddr_un sa;
	int fd = socket(AF_UNIX, SOCK_STREAM, 0);

	fake_sync(); /* publish the fake state the test set before connecting */
	memset(&sa, 0, sizeof sa);
	sa.sun_family = AF_UNIX;
	if (snprintf(sa.sun_path, sizeof sa.sun_path, "%s", path) >= (int)sizeof sa.sun_path) {
		fprintf(stderr, "socket path too long\n");
		exit(2);
	}
	if (fd < 0 || connect(fd, (struct sockaddr *)&sa, sizeof sa) != 0) {
		perror("connect");
		exit(2);
	}
	return fd;
}

static void send_str(int fd, const char *s, size_t n)
{
	while (n > 0) {
		ssize_t w = send(fd, s, n, 0);

		if (w <= 0)
			return;
		s += w;
		n -= (size_t)w;
	}
}

static long long mono_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* Read until `want` newlines, EOF or timeout. Returns bytes read. */
static size_t slurp(int fd, char *buf, size_t cap, int want, int timeout_ms, bool *eof)
{
	size_t have = 0;
	int lines = 0;
	long long end = mono_ms() + timeout_ms;

	*eof = false;
	while (lines < want && have + 1 < cap) {
		struct pollfd p = {fd, POLLIN, 0};
		long long left = end - mono_ms();
		ssize_t r;

		if (left <= 0 || poll(&p, 1, (int)left) <= 0)
			break;
		r = recv(fd, buf + have, cap - 1 - have, 0);
		if (r <= 0) {
			*eof = true;
			break;
		}
		while (r-- > 0)
			if (buf[have++] == '\n')
				lines++;
	}
	buf[have] = '\0';
	fake_sync(); /* the reply orders what the server wrote before the test reads it */
	return have;
}

typedef struct srv {
	fake_sys_state s;
	ntfsmac_ctl_sys sys;
	ntfsmac_ctl_replay replay;
	ntfsmac_ctl_env env;
	fake_ops_state o;
	ntfsmac_ctl_ops ops;
	ntfsmac_ctl *ctl;
} srv;

static void srv_start(srv *v)
{
	memset(v, 0, sizeof *v);
	fake_sys_init(&v->s, &v->sys);
	ntfsmac_ctl_replay_init(&v->replay);
	v->env.sys = &v->sys;
	v->env.replay = &v->replay;
	v->env.instance_lock_path = lockpath;
	v->ops = fake_ops();
	v->o.status = NTFSMAC_DMN_OK;
	v->o.reply = "{\"ok\":true,\"volumes\":[]}";
	CHECK_EQ_INT(ntfsmac_ctl_start_env(path, &v->ops, &v->o, &v->env, &v->ctl), NTFSMAC_DMN_OK);
}

static void test_start_stop(void)
{
	srv v;
	ntfsmac_ctl *c = (ntfsmac_ctl *)1;
	struct stat st;
	char longpath[300];
	int fd;

	/* arguments */
	memset(&v, 0, sizeof v);
	fake_sys_init(&v.s, &v.sys);
	ntfsmac_ctl_replay_init(&v.replay);
	v.env.sys = &v.sys;
	v.env.replay = &v.replay;
	v.ops = fake_ops();
	CHECK_EQ_INT(ntfsmac_ctl_start_env(NULL, &v.ops, &v.o, &v.env, &c), NTFSMAC_DMN_E_INVAL);
	CHECK(c == NULL);
	CHECK_EQ_INT(ntfsmac_ctl_start_env(path, NULL, &v.o, &v.env, &c), NTFSMAC_DMN_E_INVAL);
	CHECK_EQ_INT(ntfsmac_ctl_start_env(path, &v.ops, &v.o, NULL, &c), NTFSMAC_DMN_E_INVAL);
	CHECK_EQ_INT(ntfsmac_ctl_start_env(path, &v.ops, &v.o, &v.env, NULL), NTFSMAC_DMN_E_INVAL);
	memset(longpath, 'a', sizeof longpath);
	longpath[sizeof longpath - 1] = '\0';
	CHECK_EQ_INT(ntfsmac_ctl_start_env(longpath, &v.ops, &v.o, &v.env, &c), NTFSMAC_DMN_E_INVAL);
	CHECK_EQ_INT(ntfsmac_ctl_start_env("/nonexistent-dir/x/s", &v.ops, &v.o, &v.env, &c), NTFSMAC_DMN_E_IO);
	CHECK(c == NULL);
	ntfsmac_ctl_stop(NULL);

	/* a regular file at the path is never removed */
	fd = open(path, O_CREAT | O_WRONLY, 0600);
	CHECK(fd >= 0);
	close(fd);
	CHECK_EQ_INT(ntfsmac_ctl_start_env(path, &v.ops, &v.o, &v.env, &c), NTFSMAC_DMN_E_IO);
	CHECK(stat(path, &st) == 0 && S_ISREG(st.st_mode));
	unlink(path);

	/* normal start: socket with mode 0660; stop removes it */
	srv_start(&v);
	CHECK(stat(path, &st) == 0);
	CHECK(S_ISSOCK(st.st_mode));
	CHECK_EQ_INT(st.st_mode & 07777, 0660);
	ntfsmac_ctl_stop(v.ctl);
	CHECK(stat(path, &st) != 0);

	/* a stale socket file from a crashed daemon is replaced */
	{
		struct sockaddr_un sa;
		int s = socket(AF_UNIX, SOCK_STREAM, 0);

		memset(&sa, 0, sizeof sa);
		sa.sun_family = AF_UNIX;
		if (snprintf(sa.sun_path, sizeof sa.sun_path, "%s", path) >= (int)sizeof sa.sun_path) {
			fprintf(stderr, "socket path too long\n");
			exit(2);
		}
		CHECK(bind(s, (struct sockaddr *)&sa, sizeof sa) == 0);
		close(s); /* the file stays, nobody listens */
	}
	srv_start(&v);
	{
		char buf[256];
		bool eof;
		int c1 = dial();

		send_str(c1, "{\"cmd\":\"list\"}\n", 15);
		slurp(c1, buf, sizeof buf, 1, 2000, &eof);
		CHECK(strcmp(buf, "{\"ok\":true,\"volumes\":[]}\n") == 0);
		close(c1);
	}
	ntfsmac_ctl_stop(v.ctl);
}

static void test_framing(void)
{
	srv v;
	char buf[2048];
	bool eof;
	int fd;

	srv_start(&v);

	/* one request, one reply */
	fd = dial();
	send_str(fd, "{\"cmd\":\"list\"}\n", 15);
	slurp(fd, buf, sizeof buf, 1, 2000, &eof);
	CHECK(strcmp(buf, "{\"ok\":true,\"volumes\":[]}\n") == 0);
	/* the connection stays open for the next request */
	send_str(fd, "{\"cmd\":\"status\",\"bsd\":\"disk9s9\"}\n", 33);
	slurp(fd, buf, sizeof buf, 1, 2000, &eof);
	CHECK(strncmp(buf, "{\"ok\":true", 10) == 0);
	CHECK(strcmp(v.o.bsd, "disk9s9") == 0);
	close(fd);

	/* two requests in one write, a bad one in the middle: three replies in order */
	fd = dial();
	{
		const char two[] = "{\"cmd\":\"list\"}\nnot json\n{\"cmd\":\"doctor\"}\n";

		send_str(fd, two, sizeof two - 1);
	}
	slurp(fd, buf, sizeof buf, 3, 2000, &eof);
	CHECK(strstr(buf, "{\"ok\":true,\"volumes\":[]}\n{\"ok\":false,\"error\":\"bad_json\"}\n"
			  "{\"ok\":true,\"volumes\":[]}\n") == buf);
	CHECK_EQ_INT(v.o.calls[NTFSMAC_CTL_CMD_DOCTOR], 1);
	close(fd);

	/* T-M7-167: `version`, the whole line, and no operation runs for it */
	{
		int before = fake_total_calls(&v.o);

		fd = dial();
		send_str(fd, "{\"cmd\":\"version\"}\n", 18);
		slurp(fd, buf, sizeof buf, 1, 2000, &eof);
		CHECK(strcmp(buf, "{\"ok\":true,\"version\":\"" NTFSMAC_TEST_VERSION "\",\"protocol\":1}\n") == 0);
		CHECK_EQ_INT(fake_total_calls(&v.o), before);
		close(fd);
	}

	/* a request cut in two writes */
	fd = dial();
	send_str(fd, "{\"cmd\":", 7);
	usleep(50000);
	send_str(fd, "\"list\"}\n", 8);
	slurp(fd, buf, sizeof buf, 1, 2000, &eof);
	CHECK(strncmp(buf, "{\"ok\":true", 10) == 0);
	close(fd);

	/* last request without a newline, then half-close: still answered */
	fd = dial();
	send_str(fd, "{\"cmd\":\"list\"}", 14);
	shutdown(fd, SHUT_WR);
	slurp(fd, buf, sizeof buf, 1, 2000, &eof);
	CHECK(strncmp(buf, "{\"ok\":true", 10) == 0);
	close(fd);

	/* an empty line is a bad request, not a crash */
	fd = dial();
	send_str(fd, "\n", 1);
	slurp(fd, buf, sizeof buf, 1, 2000, &eof);
	CHECK(strcmp(buf, "{\"ok\":false,\"error\":\"bad_json\"}\n") == 0);
	close(fd);

	/* a client that connects and closes without a word */
	fd = dial();
	close(fd);

	ntfsmac_ctl_stop(v.ctl);
}

static void test_limits(void)
{
	srv v;
	char buf[4096];
	char *big;
	bool eof;
	int fd, i;
	time_t t0;

	srv_start(&v);

	/* a line of 4097 bytes without a newline: line_too_long, then the connection is closed */
	big = malloc(NTFSMAC_CTL_LINE_MAX + 100);
	memset(big, 'a', NTFSMAC_CTL_LINE_MAX + 100);
	fd = dial();
	send_str(fd, big, NTFSMAC_CTL_LINE_MAX + 100);
	slurp(fd, buf, sizeof buf, 2, 2000, &eof);
	CHECK(strcmp(buf, "{\"ok\":false,\"error\":\"line_too_long\"}\n") == 0);
	close(fd);

	/* exactly 4096 bytes and a newline is a line (a bad one) */
	fd = dial();
	big[NTFSMAC_CTL_LINE_MAX] = '\n';
	send_str(fd, big, NTFSMAC_CTL_LINE_MAX + 1);
	slurp(fd, buf, sizeof buf, 1, 2000, &eof);
	CHECK(strcmp(buf, "{\"ok\":false,\"error\":\"bad_json\"}\n") == 0);
	close(fd);
	free(big);
	CHECK_EQ_INT(fake_total_calls(&v.o), 0);

	/* at most 8 requests per connection: the 9th is not answered */
	fd = dial();
	for (i = 0; i < 9; i++)
		send_str(fd, "{\"cmd\":\"list\"}\n", 15);
	{
		char *many = malloc(8192);
		int lines = 0;
		size_t n, k;

		n = slurp(fd, many, 8192, 9, 2000, &eof);
		for (k = 0; k < n; k++)
			if (many[k] == '\n')
				lines++;
		CHECK_EQ_INT(lines, 8);
		free(many);
	}
	close(fd);

	/* an idle client does not hold the server for longer than the deadline */
	fd = dial();
	t0 = time(NULL);
	{
		int fd2 = dial();

		send_str(fd2, "{\"cmd\":\"list\"}\n", 15);
		slurp(fd2, buf, sizeof buf, 1, 9000, &eof);
		CHECK(strncmp(buf, "{\"ok\":true", 10) == 0);
		close(fd2);
	}
	CHECK(time(NULL) - t0 <= 7);
	close(fd);

	ntfsmac_ctl_stop(v.ctl);
}

static void test_peer(void)
{
	srv v;
	char buf[512];
	bool eof;
	int fd;

	srv_start(&v);

	/* the peer cannot be identified: closed without a reply, nothing called */
	v.s.peer_rc = -1;
	fd = dial();
	send_str(fd, "{\"cmd\":\"list\"}\n", 15);
	slurp(fd, buf, sizeof buf, 1, 2000, &eof);
	CHECK_EQ_INT(strlen(buf), 0);
	CHECK(eof);
	close(fd);
	CHECK_EQ_INT(fake_total_calls(&v.o), 0);
	v.s.peer_rc = 0;

	/* neither console user nor admin: closed at once, nothing read, nothing sent */
	v.s.socket_peer.console_user = false;
	v.s.socket_peer.admin = false;
	fd = dial();
	send_str(fd, "{\"cmd\":\"list\"}\n", 15);
	slurp(fd, buf, sizeof buf, 1, 2000, &eof);
	CHECK_EQ_INT(strlen(buf), 0);
	CHECK(eof);
	close(fd);
	CHECK_EQ_INT(fake_total_calls(&v.o), 0);

	/*
	 * journal_clear and repair are not served on the socket at all (ADR-019 amendment): even
	 * a peer that would pass every check gets `wrong_channel`, no check runs and no operation
	 * is called. The privileged path through the handler is tested in ctl_handle.c.
	 */
	v.s.socket_peer = good_peer();
	v.s.socket_peer.uid = 777;
	fd = dial();
	{
		const char *req = "{\"cmd\":\"journal_clear\",\"bsd\":\"disk3s2\",\"confirm_label\":\"L\","
				  "\"confirm_serial\":\"00000001\",\"auth\":\"" GOOD_AUTH "\"}\n";

		send_str(fd, req, strlen(req));
	}
	slurp(fd, buf, sizeof buf, 1, 2000, &eof);
	CHECK(strstr(buf, "\"reason\":\"wrong_channel\"") != NULL);
	CHECK_EQ_INT(v.o.calls[NTFSMAC_CTL_CMD_JOURNAL_CLEAR], 0);
	CHECK_EQ_INT(v.s.authz_calls, 0);
	close(fd);
	/* the peer record from the socket still reaches the operations it serves (status) */
	fd = dial();
	send_str(fd, "{\"cmd\":\"status\",\"bsd\":\"disk3s2\"}\n", 33);
	slurp(fd, buf, sizeof buf, 1, 2000, &eof);
	CHECK(strncmp(buf, "{\"ok\":true", 10) == 0);
	close(fd);

	ntfsmac_ctl_stop(v.ctl);
}

/* U-CTL-SOCK-06: one thread, so a refused or silent peer must cost almost nothing (M3). */
static void test_dos(void)
{
	srv v;
	char buf[512];
	bool eof;
	int silent[6], fd, i;
	long long t0, dt;

	srv_start(&v);

	/* refused peers: each is closed with no read; a line of requests behind them is not delayed */
	v.s.socket_peer.console_user = false;
	v.s.socket_peer.admin = false;
	t0 = mono_ms();
	for (i = 0; i < 6; i++)
		silent[i] = dial(); /* connect and say nothing */
	for (i = 0; i < 6; i++) {
		slurp(silent[i], buf, sizeof buf, 1, 2000, &eof);
		CHECK(eof); /* closed by the server, not by the 5 s deadline */
		CHECK_EQ_INT(strlen(buf), 0);
		close(silent[i]);
	}
	dt = mono_ms() - t0;
	CHECK(dt < 700);
	v.s.socket_peer = good_peer();
	fd = dial();
	send_str(fd, "{\"cmd\":\"list\"}\n", 15);
	slurp(fd, buf, sizeof buf, 1, 2000, &eof);
	CHECK(strncmp(buf, "{\"ok\":true", 10) == 0);
	close(fd);
	CHECK_EQ_INT(fake_total_calls(&v.o), 1);

	/* an allowed peer that sends no byte is dropped after about a second, not five */
	{
		int idle = dial(), fd2;

		t0 = mono_ms();
		fd2 = dial();
		send_str(fd2, "{\"cmd\":\"list\"}\n", 15);
		slurp(fd2, buf, sizeof buf, 1, 4000, &eof);
		dt = mono_ms() - t0;
		CHECK(strncmp(buf, "{\"ok\":true", 10) == 0);
		CHECK(dt >= 800 && dt < 2500);
		slurp(idle, buf, sizeof buf, 1, 500, &eof);
		CHECK(eof); /* the idle one was closed with no reply */
		CHECK_EQ_INT(strlen(buf), 0);
		close(idle);
		close(fd2);
	}

	/* a client that sends one byte in time keeps the longer deadline for the rest of its line */
	fd = dial();
	send_str(fd, "{", 1);
	usleep(1500000);
	send_str(fd, "\"cmd\":\"list\"}\n", 14);
	slurp(fd, buf, sizeof buf, 1, 3000, &eof);
	CHECK(strncmp(buf, "{\"ok\":true", 10) == 0);
	close(fd);

	ntfsmac_ctl_stop(v.ctl);
}

/* Send `n` pipelined copies of `line` (with its newline) in one write. */
static void send_many(int fd, const char *line, int n)
{
	char big[2048];
	size_t len = strlen(line), have = 0;
	int i;

	for (i = 0; i < n && have + len < sizeof big; i++) {
		memcpy(big + have, line, len);
		have += len;
	}
	send_str(fd, big, have);
}

/* How long until the server answers a new client, from now. */
static long long time_to_serve(void)
{
	char buf[512];
	bool eof;
	long long t0 = mono_ms();
	int fd = dial();

	send_str(fd, "{\"cmd\":\"list\"}\n", 15);
	slurp(fd, buf, sizeof buf, 1, 30000, &eof);
	close(fd);
	CHECK(strncmp(buf, "{\"ok\":true", 10) == 0);
	return mono_ms() - t0;
}

/*
 * U-CTL-SOCK-12 (T-M7-14): one connection holds the one server thread for a bounded time.
 *   a. Eight pipelined requests whose operations each block for the longest bound an operation has
 *      (NTFSMAC_CTL_OP_MAX_MS): the first is the only one run (a slow request ends its connection),
 *      and the thread is free for the next client within that bound plus a margin, well under
 *      NTFSMAC_CTL_CONN_HOLD_MAX_MS. Before the fix this took 8 times the bound.
 *   b. Fast requests (under NTFSMAC_CTL_SLOW_REQUEST_MS) pipelined past the deadline (the seam sets
 *      it to 1 s): those that would start after the deadline are not run and get no reply.
 *   c. A request that arrives after the deadline is not run.
 */
static void test_conn_bound(void)
{
	srv v;
	char buf[4096];
	bool eof;
	int fd, lines;
	size_t n, k;
	long long t0, dt;

	signal(SIGPIPE, SIG_IGN); /* c. writes to a connection the server has closed */
	srv_start(&v);
	CHECK(NTFSMAC_CTL_CONN_HOLD_MAX_MS <= 10000u);

	/* a. */
	v.o.delay_ms = NTFSMAC_CTL_OP_MAX_MS;
	fd = dial();
	t0 = mono_ms();
	send_many(fd, "{\"cmd\":\"doctor\"}\n", 8);
	n = slurp(fd, buf, sizeof buf, 8, (int)NTFSMAC_CTL_CONN_HOLD_MAX_MS + 3000, &eof);
	dt = mono_ms() - t0;
	for (lines = 0, k = 0; k < n; k++)
		lines += buf[k] == '\n';
	CHECK_EQ_INT(lines, 1);
	CHECK(eof);
	/* far under the 8 x 4 s of the old code; a wide margin for a loaded or sanitized run */
	CHECK(dt < (long long)NTFSMAC_CTL_OP_MAX_MS + 4000);
	close(fd);
	CHECK_EQ_INT(v.o.calls[NTFSMAC_CTL_CMD_DOCTOR], 1);
	v.o.delay_ms = 0;
	CHECK(time_to_serve() < 1000);
	ntfsmac_ctl_stop(v.ctl);

	/* b. */
	srv_start(&v);
	v.env.conn_deadline_ms = 1000;
	ntfsmac_ctl_stop(v.ctl);
	CHECK_EQ_INT(ntfsmac_ctl_start_env(path, &v.ops, &v.o, &v.env, &v.ctl), NTFSMAC_DMN_OK);
	v.o.delay_ms = 400; /* starts at about 0, 400 and 800 ms; the 4th would start at 1200 */
	fd = dial();
	t0 = mono_ms();
	send_many(fd, "{\"cmd\":\"status\",\"bsd\":\"disk4s1\"}\n", 8);
	n = slurp(fd, buf, sizeof buf, 8, 5000, &eof);
	dt = mono_ms() - t0;
	for (lines = 0, k = 0; k < n; k++)
		lines += buf[k] == '\n';
	/* Counts, not wall time: at most 3 can start before the deadline (at 0, 400 and 800 ms; a
	 * slow run starts fewer), never all 8, and every request that ran was answered. */
	CHECK(lines >= 1 && lines <= 3);
	CHECK_EQ_INT(v.o.calls[NTFSMAC_CTL_CMD_STATUS], lines);
	CHECK(eof);
	CHECK(dt < 1000 + 400 + 4000);
	close(fd);

	/* c. */
	v.o.delay_ms = 0;
	fd = dial();
	send_str(fd, "{", 1); /* in time for the first byte */
	usleep(1300000);      /* the rest after the deadline of 1 s */
	send_str(fd, "\"cmd\":\"list\"}\n", 14);
	n = slurp(fd, buf, sizeof buf, 1, 2000, &eof);
	CHECK_EQ_INT(n, 0);
	CHECK(eof);
	close(fd);
	CHECK_EQ_INT(v.o.calls[NTFSMAC_CTL_CMD_LIST], 0);
	ntfsmac_ctl_stop(v.ctl);
}

/*
 * U-CTL-SOCK-14 (T-M7-34): one client holds the serving thread with a slow `unmount` (2 s), then
 * 20 more allowed clients connect with a plain blocking connect(). None is refused (on macOS a
 * connect to a full accept queue fails with ECONNREFUSED at once; before the fix client 9 was
 * refused), and after the slow operation the server answers `list`.
 */
static void test_busy_no_refusal(void)
{
	srv v;
	char buf[512];
	bool eof;
	int hold, fds[20], refused = 0, other = 0, i, fd;
	const char *req = "{\"cmd\":\"unmount\",\"bsd\":\"disk4s1\"}\n";

	srv_start(&v);
	v.o.delay_ms = 2000;
	hold = dial();
	send_str(hold, req, strlen(req));
	usleep(200000); /* the request is in the operation */
	for (i = 0; i < 20; i++) {
		struct sockaddr_un sa;

		fds[i] = socket(AF_UNIX, SOCK_STREAM, 0);
		memset(&sa, 0, sizeof sa);
		sa.sun_family = AF_UNIX;
		CHECK(snprintf(sa.sun_path, sizeof sa.sun_path, "%s", path) < (int)sizeof sa.sun_path);
		if (fds[i] >= 0 && connect(fds[i], (struct sockaddr *)&sa, sizeof sa) != 0) {
			if (errno == ECONNREFUSED)
				refused++;
			else
				other++;
			close(fds[i]);
			fds[i] = -1;
		}
	}
	CHECK_EQ_INT(refused, 0);
	CHECK_EQ_INT(other, 0);
	for (i = 0; i < 20; i++)
		if (fds[i] >= 0)
			close(fds[i]); /* they said nothing: served at once with EOF */
	slurp(hold, buf, sizeof buf, 1, 5000, &eof);
	CHECK(strncmp(buf, "{\"ok\":true", 10) == 0);
	close(hold);
	v.o.delay_ms = 0;
	fd = dial();
	send_str(fd, "{\"cmd\":\"list\"}\n", 15);
	slurp(fd, buf, sizeof buf, 1, 5000, &eof);
	CHECK(strncmp(buf, "{\"ok\":true", 10) == 0);
	close(fd);
	ntfsmac_ctl_stop(v.ctl);
}

/*
 * U-CTL-SOCK-13 (T-M7-34): refused peers that connect and close in a loop (two threads, 2 s)
 * while an allowed client sends `list` every 10 ms through ntfsmac_cli_exchange(). Each flood
 * socket is bound to a name that ends in ".deny"; the fake lookups make such a peer uid 666,
 * neither console user nor admin, and every other peer the good one. Every exchange must answer
 * within 1 s. Timing based, with a fake lookup cheaper than the real one: it guards the
 * refused-uid cache of the acceptor, it is not the proof of T-M7-34 (that is U-CTL-SOCK-14).
 */
static atomic_int g_flood_stop;

static int flood_kind(int fd)
{
	struct sockaddr_un sa;
	socklen_t len = sizeof sa;

	memset(&sa, 0, sizeof sa);
	if (getpeername(fd, (struct sockaddr *)&sa, &len) != 0)
		return -1;
	if (len <= (socklen_t)offsetof(struct sockaddr_un, sun_path) || sa.sun_path[0] == '\0')
		return 0; /* not bound (the CLI), or the peer is gone */
	return strstr(sa.sun_path, ".deny") != NULL;
}

static int flood_peer_from_fd(void *ctx, int fd, ntfsmac_ctl_peer *out)
{
	int k = flood_kind(fd);

	(void)ctx;
	if (k < 0)
		return -1;
	*out = good_peer();
	if (k == 1) {
		out->uid = 666;
		out->console_user = false;
		out->admin = false;
	}
	return 0;
}

static int flood_uid_from_fd(void *ctx, int fd, uid_t *uid)
{
	int k = flood_kind(fd);

	(void)ctx;
	if (k < 0)
		return -1;
	*uid = k == 1 ? 666 : 501;
	return 0;
}

static void *flood_main(void *arg)
{
	struct sockaddr_un me, to;
	char name[sizeof me.sun_path];

	memset(&me, 0, sizeof me);
	me.sun_family = AF_UNIX;
	memset(&to, 0, sizeof to);
	to.sun_family = AF_UNIX;
	if (snprintf(name, sizeof name, "%s/f%d.deny", dir, (int)(intptr_t)arg) >= (int)sizeof name ||
	    snprintf(to.sun_path, sizeof to.sun_path, "%s", path) >= (int)sizeof to.sun_path) {
		fprintf(stderr, "socket path too long\n");
		exit(2);
	}
	memcpy(me.sun_path, name, sizeof me.sun_path);
	while (!atomic_load(&g_flood_stop)) {
		int fd = socket(AF_UNIX, SOCK_STREAM, 0);

		if (fd < 0)
			continue;
		(void)unlink(name);
		if (bind(fd, (struct sockaddr *)&me, sizeof me) == 0)
			(void)connect(fd, (struct sockaddr *)&to, sizeof to); /* refused at times: fine */
		close(fd);
	}
	(void)unlink(name);
	return NULL;
}

static void test_flood_refused(void)
{
	srv v;
	pthread_t th[2];
	long long t_end, worst = 0;
	int n = 0, failed = 0, slow = 0, i;

	srv_start(&v);
	v.sys.peer_from_fd = flood_peer_from_fd;
	v.sys.peer_uid_from_fd = flood_uid_from_fd;
	ntfsmac_ctl_stop(v.ctl);
	CHECK_EQ_INT(ntfsmac_ctl_start_env(path, &v.ops, &v.o, &v.env, &v.ctl), NTFSMAC_DMN_OK);

	atomic_store(&g_flood_stop, 0);
	for (i = 0; i < 2; i++)
		CHECK(pthread_create(&th[i], NULL, flood_main, (void *)(intptr_t)i) == 0);
	t_end = mono_ms() + 2000;
	while (mono_ms() < t_end) {
		char reply[512], why[160];
		long long t0 = mono_ms(), dt;

		fake_sync();
		if (ntfsmac_cli_exchange(path, "{\"cmd\":\"list\"}", 3000, reply, sizeof reply, why,
					 sizeof why) != 0 ||
		    strncmp(reply, "{\"ok\":true", 10) != 0) {
			if (failed == 0)
				fprintf(stderr, "U-CTL-SOCK-13: exchange %d failed: %s\n", n, why);
			failed++;
		}
		fake_sync();
		dt = mono_ms() - t0;
		if (dt > worst)
			worst = dt;
		if (dt >= 1000)
			slow++;
		n++;
		usleep(10000);
	}
	atomic_store(&g_flood_stop, 1);
	for (i = 0; i < 2; i++)
		pthread_join(th[i], NULL);
	if (failed != 0 || slow != 0)
		fprintf(stderr, "U-CTL-SOCK-13: %d exchanges, %d failed, %d slow, worst %lld ms\n", n,
			failed, slow, worst);
	CHECK(n > 10);
	CHECK_EQ_INT(failed, 0);
	CHECK_EQ_INT(slow, 0);
	ntfsmac_ctl_stop(v.ctl);
}

/*
 * U-CTL-SOCK-15 (T-M7-36): the directory of the socket must be a real directory of the expected
 * owner that no one else may write; otherwise the start is refused (E_DENIED) and no socket file
 * is made. The test seam `dir_check` turns on for a private directory the check the daemon makes
 * of /var/run/ntfs-macos (expected owner: the test's own uid).
 */
static void test_socket_dir(void)
{
	srv v;
	char sub[200], sock[220], lnk[200], lsock[220];
	struct stat st;
	ntfsmac_ctl *c = (ntfsmac_ctl *)1;

	snprintf(sub, sizeof sub, "%s/d", dir);
	snprintf(sock, sizeof sock, "%s/s", sub);
	snprintf(lnk, sizeof lnk, "%s/l", dir);
	snprintf(lsock, sizeof lsock, "%s/s", lnk);
	CHECK(mkdir(sub, 0755) == 0);

	memset(&v, 0, sizeof v);
	fake_sys_init(&v.s, &v.sys);
	ntfsmac_ctl_replay_init(&v.replay);
	v.env.sys = &v.sys;
	v.env.replay = &v.replay;
	v.env.instance_lock_path = lockpath;
	v.env.dir_check = true;
	v.env.dir_owner = getuid();
	v.ops = fake_ops();

	/* group-writable: refused, nothing made */
	CHECK(chmod(sub, 0775) == 0);
	CHECK_EQ_INT(ntfsmac_ctl_start_env(sock, &v.ops, &v.o, &v.env, &c), NTFSMAC_DMN_E_DENIED);
	CHECK(c == NULL);
	CHECK(lstat(sock, &st) != 0 && errno == ENOENT);
	/* writable by others: refused */
	CHECK(chmod(sub, 0757) == 0);
	CHECK_EQ_INT(ntfsmac_ctl_start_env(sock, &v.ops, &v.o, &v.env, &c), NTFSMAC_DMN_E_DENIED);
	CHECK(lstat(sock, &st) != 0 && errno == ENOENT);
	/* 0755 and the expected owner: the start works */
	CHECK(chmod(sub, 0755) == 0);
	CHECK_EQ_INT(ntfsmac_ctl_start_env(sock, &v.ops, &v.o, &v.env, &c), NTFSMAC_DMN_OK);
	CHECK(lstat(sock, &st) == 0 && S_ISSOCK(st.st_mode));
	ntfsmac_ctl_stop(c);
	c = (ntfsmac_ctl *)1;
	/* another owner than the expected one: refused */
	v.env.dir_owner = getuid() + 1;
	CHECK_EQ_INT(ntfsmac_ctl_start_env(sock, &v.ops, &v.o, &v.env, &c), NTFSMAC_DMN_E_DENIED);
	CHECK(lstat(sock, &st) != 0 && errno == ENOENT);
	v.env.dir_owner = getuid();
	/* a symbolic link to a good directory: refused, nothing made behind it */
	CHECK(symlink(sub, lnk) == 0);
	CHECK_EQ_INT(ntfsmac_ctl_start_env(lsock, &v.ops, &v.o, &v.env, &c), NTFSMAC_DMN_E_DENIED);
	CHECK(c == NULL);
	CHECK(lstat(sock, &st) != 0 && errno == ENOENT);
	/* without the seam a path of a non-root daemon is not checked (tests, --socket) */
	if (geteuid() != 0) {
		CHECK(chmod(sub, 0775) == 0);
		v.env.dir_check = false;
		CHECK_EQ_INT(ntfsmac_ctl_start_env(sock, &v.ops, &v.o, &v.env, &c), NTFSMAC_DMN_OK);
		ntfsmac_ctl_stop(c);
	}
	(void)unlink(lnk);
	(void)unlink(sock);
	(void)rmdir(sub);
}

/* The target of the links the swaps below put in place; its mode must never change. */
static char g_victim[200];

/* after the mkdir: the new directory is replaced by a link to a file */
static void swap_dir_for_link(void *ctx, const char *d)
{
	(void)ctx;
	if (rmdir(d) != 0 || symlink(g_victim, d) != 0)
		perror("swap_dir_for_link");
}

/* after the bind: the directory is renamed away and a new one holds a link at the socket's name */
static void swap_dir_after_bind(void *ctx, const char *p)
{
	char d[200], old[220], l[220];
	const char *slash = strrchr(p, '/');

	(void)ctx;
	snprintf(d, sizeof d, "%.*s", (int)(slash - p), p);
	snprintf(old, sizeof old, "%s.old", d);
	snprintf(l, sizeof l, "%s/%s", d, slash + 1);
	if (rename(d, old) != 0 || mkdir(d, 0755) != 0 || symlink(g_victim, l) != 0)
		perror("swap_dir_after_bind");
}

static void test_socket_dir_create_and_swap(void)
{
	srv v;
	char sub[200], sock[220], old[220], oldsock[240];
	struct stat st;
	ntfsmac_ctl *c = (ntfsmac_ctl *)1;
	mode_t um;
	int fd;

	snprintf(sub, sizeof sub, "%s/c", dir);
	snprintf(sock, sizeof sock, "%s/s", sub);
	snprintf(old, sizeof old, "%s.old", sub);
	snprintf(oldsock, sizeof oldsock, "%s/s", old);
	snprintf(g_victim, sizeof g_victim, "%s/victim", dir);
	fd = open(g_victim, O_CREAT | O_WRONLY, 0600);
	CHECK(fd >= 0);
	close(fd);
	CHECK(chmod(g_victim, 0600) == 0);

	memset(&v, 0, sizeof v);
	fake_sys_init(&v.s, &v.sys);
	ntfsmac_ctl_replay_init(&v.replay);
	v.env.sys = &v.sys;
	v.env.replay = &v.replay;
	v.env.instance_lock_path = lockpath;
	v.env.dir_check = true;
	v.env.dir_create = true;
	v.env.dir_owner = getuid();
	v.ops = fake_ops();

	/* made with 0755 although the umask is 077 (the daemon's) */
	um = umask(077);
	CHECK_EQ_INT(ntfsmac_ctl_start_env(sock, &v.ops, &v.o, &v.env, &c), NTFSMAC_DMN_OK);
	CHECK(stat(sub, &st) == 0 && S_ISDIR(st.st_mode));
	CHECK_EQ_INT(st.st_mode & 07777, 0755);
	ntfsmac_ctl_stop(c);
	/* an existing 0700 directory (a crash between mkdir and chmod) is set to 0755 */
	CHECK(chmod(sub, 0700) == 0);
	CHECK_EQ_INT(ntfsmac_ctl_start_env(sock, &v.ops, &v.o, &v.env, &c), NTFSMAC_DMN_OK);
	CHECK(stat(sub, &st) == 0 && (st.st_mode & 07777) == 0755);
	ntfsmac_ctl_stop(c);
	umask(um);
	CHECK(rmdir(sub) == 0);

	/* swapped for a link to a file right after the mkdir: the file is not touched, refused */
	c = (ntfsmac_ctl *)1;
	v.env.after_mkdir = swap_dir_for_link;
	CHECK_EQ_INT(ntfsmac_ctl_start_env(sock, &v.ops, &v.o, &v.env, &c), NTFSMAC_DMN_E_DENIED);
	CHECK(c == NULL);
	CHECK(stat(g_victim, &st) == 0 && (st.st_mode & 07777) == 0600);
	(void)unlink(sub);
	v.env.after_mkdir = NULL;

	/* swapped for another directory with a link at the socket's name after the bind */
	c = (ntfsmac_ctl *)1;
	v.env.after_bind = swap_dir_after_bind;
	CHECK_EQ_INT(ntfsmac_ctl_start_env(sock, &v.ops, &v.o, &v.env, &c), NTFSMAC_DMN_E_DENIED);
	CHECK(c == NULL);
	CHECK(stat(g_victim, &st) == 0 && (st.st_mode & 07777) == 0600); /* not chmod-ed through the link */
	CHECK(lstat(sock, &st) == 0 && S_ISLNK(st.st_mode));                /* the link is left alone */
	CHECK(lstat(oldsock, &st) != 0 && errno == ENOENT); /* our own socket was removed in its directory */
	v.env.after_bind = NULL;
	(void)unlink(sock);
	(void)rmdir(sub);
	(void)unlink(oldsock);
	(void)rmdir(old);
	(void)unlink(g_victim);
}

/* The scratch directory that the link of swap_dir_before_bind() points to; it must stay empty. */
static char g_scratch[200];

/* right before the bind: the directory is renamed away and a link to the scratch directory takes its name */
static void swap_dir_before_bind(void *ctx, const char *p)
{
	char d[200], old[220];
	const char *slash = strrchr(p, '/');

	(void)ctx;
	snprintf(d, sizeof d, "%.*s", (int)(slash - p), p);
	snprintf(old, sizeof old, "%s.old", d);
	if (rename(d, old) != 0 || symlink(g_scratch, d) != 0)
		perror("swap_dir_before_bind");
}

/*
 * U-CTL-SOCK-DIR-BIND (T-M7-70): bind() went by the full path, so a directory swapped for a link
 * between the check and the bind made the daemon create its socket behind the link.
 */
static void test_socket_dir_swap_before_bind(void)
{
	srv v;
	char sub[200], sock[220], old[220], oldsock[240], ssock[240];
	struct stat st;
	ntfsmac_ctl *c = (ntfsmac_ctl *)1;

	snprintf(sub, sizeof sub, "%s/b", dir);
	snprintf(sock, sizeof sock, "%s/s", sub);
	snprintf(old, sizeof old, "%s.old", sub);
	snprintf(oldsock, sizeof oldsock, "%s/s", old);
	snprintf(g_scratch, sizeof g_scratch, "%s/scratch", dir);
	snprintf(ssock, sizeof ssock, "%s/s", g_scratch);
	CHECK(mkdir(g_scratch, 0755) == 0);

	memset(&v, 0, sizeof v);
	fake_sys_init(&v.s, &v.sys);
	ntfsmac_ctl_replay_init(&v.replay);
	v.env.sys = &v.sys;
	v.env.replay = &v.replay;
	v.env.instance_lock_path = lockpath;
	v.env.dir_check = true;
	v.env.dir_create = true;
	v.env.dir_owner = getuid();
	v.ops = fake_ops();

	/* without the swap the socket is made in the directory, and the start works */
	CHECK_EQ_INT(ntfsmac_ctl_start_env(sock, &v.ops, &v.o, &v.env, &c), NTFSMAC_DMN_OK);
	CHECK(lstat(sock, &st) == 0 && S_ISSOCK(st.st_mode));
	ntfsmac_ctl_stop(c);

	c = (ntfsmac_ctl *)1;
	v.env.before_bind = swap_dir_before_bind;
	CHECK(ntfsmac_ctl_start_env(sock, &v.ops, &v.o, &v.env, &c) != NTFSMAC_DMN_OK);
	CHECK(c == NULL);
	v.env.before_bind = NULL;
	/* nothing was made behind the link */
	CHECK(lstat(ssock, &st) != 0 && errno == ENOENT);
	CHECK(lstat(sub, &st) == 0 && S_ISLNK(st.st_mode)); /* the link is left alone */
	/* the socket bound in the checked directory was removed there at the refusal */
	CHECK(lstat(oldsock, &st) != 0 && errno == ENOENT);

	(void)unlink(ssock);
	(void)unlink(sub);
	(void)unlink(oldsock);
	(void)rmdir(old);
	(void)rmdir(g_scratch);
}

/* right before the bind: a file takes the socket's name */
static void plant_file_before_bind(void *ctx, const char *p)
{
	int fd = open(p, O_CREAT | O_EXCL | O_WRONLY, 0600);

	(void)ctx;
	if (fd < 0)
		perror("plant_file_before_bind");
	else
		close(fd);
}

/* the same with a socket of somebody else, which the daemon must not take for its own and remove */
static void plant_socket_before_bind(void *ctx, const char *p)
{
	struct sockaddr_un sa;
	int fd = socket(AF_UNIX, SOCK_STREAM, 0);

	(void)ctx;
	memset(&sa, 0, sizeof sa);
	sa.sun_family = AF_UNIX;
	snprintf(sa.sun_path, sizeof sa.sun_path, "%s", p);
	if (fd < 0 || bind(fd, (struct sockaddr *)&sa, sizeof sa) != 0)
		perror("plant_socket_before_bind");
	if (fd >= 0)
		close(fd);
}

/* all of them: a lost one can have a higher number than those that were closed again */
static int open_fds(void)
{
	int fd, n = 0;

	for (fd = 0; fd < 256; fd++)
		n += fcntl(fd, F_GETFD) != -1;
	return n;
}

/*
 * U-CTL-SOCK-16: the bind is made in a short child, on the socket of this process. A bind that fails
 * there fails the start here, leaves the file or the foreign socket alone and leaves no descriptor open.
 */
static void test_bind_fails(void)
{
	srv v;
	struct stat st;
	ntfsmac_ctl *c = (ntfsmac_ctl *)1;
	int fds0;

	srv_start(&v); /* the start works, and with it the environment for the second one is set */
	ntfsmac_ctl_stop(v.ctl);
	fds0 = open_fds();
	v.env.before_bind = plant_file_before_bind;
	CHECK_EQ_INT(ntfsmac_ctl_start_env(path, &v.ops, &v.o, &v.env, &c), NTFSMAC_DMN_E_IO);
	CHECK(c == NULL);
	CHECK(lstat(path, &st) == 0 && S_ISREG(st.st_mode));
	CHECK_EQ_INT(open_fds(), fds0);
	(void)unlink(path);

	c = (ntfsmac_ctl *)1;
	v.env.before_bind = plant_socket_before_bind;
	CHECK_EQ_INT(ntfsmac_ctl_start_env(path, &v.ops, &v.o, &v.env, &c), NTFSMAC_DMN_E_IO);
	CHECK(c == NULL);
	CHECK(lstat(path, &st) == 0 && S_ISSOCK(st.st_mode));
	CHECK_EQ_INT(open_fds(), fds0);
	(void)unlink(path);
}

/* U-CTL-SOCK-07: a live daemon is never taken over (L2). */
static void test_live_socket(void)
{
	srv v;
	ntfsmac_ctl *second = (ntfsmac_ctl *)1;
	ntfsmac_dmn_status st;
	char buf[256];
	bool eof;
	int fd;

	srv_start(&v);
	st = ntfsmac_ctl_start_env(path, &v.ops, &v.o, &v.env, &second);
	CHECK_EQ_INT(st, NTFSMAC_DMN_E_BUSY);
	CHECK(second == NULL);

	/* the first daemon still owns the path and still answers */
	fd = dial();
	send_str(fd, "{\"cmd\":\"list\"}\n", 15);
	slurp(fd, buf, sizeof buf, 1, 2000, &eof);
	CHECK(strncmp(buf, "{\"ok\":true", 10) == 0);
	close(fd);
	ntfsmac_ctl_stop(v.ctl);

	/* after a clean stop the path is free again */
	srv_start(&v);
	ntfsmac_ctl_stop(v.ctl);
}

/* connect() that may fail; -1 then (a full queue refuses on macOS). */
static int dial_try(void)
{
	struct sockaddr_un sa;
	int fd = socket(AF_UNIX, SOCK_STREAM, 0);

	fake_sync();
	memset(&sa, 0, sizeof sa);
	sa.sun_family = AF_UNIX;
	if (snprintf(sa.sun_path, sizeof sa.sun_path, "%s", path) >= (int)sizeof sa.sun_path) {
		fprintf(stderr, "socket path too long\n");
		exit(2);
	}
	if (fd >= 0 && connect(fd, (struct sockaddr *)&sa, sizeof sa) != 0) {
		close(fd);
		fd = -1;
	}
	return fd;
}

/*
 * U-CTL-SOCK-07b (T-M7-35): a live daemon whose one serving thread is busy and whose accept queue
 * may be full (on macOS a connect to a full queue is refused with ECONNREFUSED, as for a stale
 * file) is not taken for a crashed one. The second start is refused by the instance lock, the
 * path still names the first server's socket, and the first answers once its operation returns.
 */
static void test_live_socket_full_queue(void)
{
	srv v;
	ntfsmac_ctl *second = (ntfsmac_ctl *)1;
	struct stat before, after;
	char buf[256];
	bool eof;
	int gate[2], hold, more[12], i, fd;

	CHECK(pipe(gate) == 0);
	srv_start(&v);
	CHECK(lstat(path, &before) == 0);
	v.o.block = true;
	v.o.block_fd = gate[0];
	hold = dial();
	{
		const char *req = "{\"cmd\":\"unmount\",\"bsd\":\"disk4s1\"}\n";

		send_str(hold, req, strlen(req));
	}
	usleep(200000); /* the request is in the operation, which waits for the gate */
	for (i = 0; i < 12; i++)
		more[i] = dial_try(); /* some may be refused while the queue is full: fine */

	CHECK_EQ_INT(ntfsmac_ctl_start_env(path, &v.ops, &v.o, &v.env, &second), NTFSMAC_DMN_E_BUSY);
	CHECK(second == NULL);
	CHECK(lstat(path, &after) == 0);
	CHECK(S_ISSOCK(after.st_mode) && after.st_dev == before.st_dev && after.st_ino == before.st_ino);

	CHECK(write(gate[1], "x", 1) == 1); /* release the operation */
	slurp(hold, buf, sizeof buf, 1, 3000, &eof);
	CHECK(strncmp(buf, "{\"ok\":true", 10) == 0);
	close(hold);
	for (i = 0; i < 12; i++)
		if (more[i] >= 0)
			close(more[i]);
	v.o.block = false;
	for (i = 0; i < 50 && (fd = dial_try()) < 0; i++)
		usleep(100000); /* the closed ones still in the queue are taken first */
	CHECK(fd >= 0);
	send_str(fd, "{\"cmd\":\"list\"}\n", 15);
	slurp(fd, buf, sizeof buf, 1, 5000, &eof);
	CHECK(strncmp(buf, "{\"ok\":true", 10) == 0);
	close(fd);
	ntfsmac_ctl_stop(v.ctl);
	close(gate[0]);
	close(gate[1]);
}

/*
 * A bare listener at `path` that never accepts, its queue filled by non-blocking connects until the
 * kernel refuses one (macOS: ECONNREFUSED; Linux: EAGAIN). The descriptors go to `fds` (the
 * listener is fds[0]); returns how many, or 0 when the queue could not be filled.
 */
static int full_listener(int *fds, int cap)
{
	struct sockaddr_un sa;
	int n = 0, e = 0;

	memset(&sa, 0, sizeof sa);
	sa.sun_family = AF_UNIX;
	if (snprintf(sa.sun_path, sizeof sa.sun_path, "%s", path) >= (int)sizeof sa.sun_path) {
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

/*
 * U-CTL-SOCK-07b, the stale decision of bind_socket() itself (T-M7-35): the path is a bare listener
 * whose queue is really full, so a connect is refused as for a crashed daemon's file (macOS).
 *   a. no instance lock at all: E_BUSY, the file is not touched;
 *   b. the lock is held by another descriptor: E_BUSY, the file is not touched;
 *   c. the starter takes the free lock: the file is taken for stale and replaced (macOS; on Linux
 *      a full queue answers EAGAIN, which is not a refusal, so it stays E_BUSY there too).
 */
static void test_full_queue_stale(void)
{
	int kase;

	for (kase = 0; kase < 3; kase++) {
		srv v;
		ntfsmac_ctl *c = (ntfsmac_ctl *)1;
		struct stat before, after;
		int fds[256], n, k, other = -1;
		ntfsmac_dmn_status want = NTFSMAC_DMN_E_BUSY;

		memset(&v, 0, sizeof v);
		fake_sys_init(&v.s, &v.sys);
		ntfsmac_ctl_replay_init(&v.replay);
		v.env.sys = &v.sys;
		v.env.replay = &v.replay;
		v.ops = fake_ops();
		v.o.status = NTFSMAC_DMN_OK;
		v.o.reply = "{\"ok\":true,\"volumes\":[]}";
		unlink(path);
		n = full_listener(fds, (int)(sizeof fds / sizeof fds[0]));
		CHECK(n > 1);
		CHECK(lstat(path, &before) == 0);
		if (kase >= 1)
			v.env.instance_lock_path = lockpath;
		if (kase == 1)
			CHECK_EQ_INT(ntfsmac_instance_lock(lockpath, &other), NTFSMAC_DMN_OK);
#if defined(__APPLE__)
		if (kase == 2)
			want = NTFSMAC_DMN_OK;
#endif
		CHECK_EQ_INT(ntfsmac_ctl_start_env(path, &v.ops, &v.o, &v.env, &c), want);
		CHECK(lstat(path, &after) == 0 && S_ISSOCK(after.st_mode));
		if (want == NTFSMAC_DMN_OK) {
			char buf[256];
			bool eof;
			int fd;

			CHECK(after.st_ino != before.st_ino || after.st_dev != before.st_dev);
			fd = dial();
			send_str(fd, "{\"cmd\":\"list\"}\n", 15);
			slurp(fd, buf, sizeof buf, 1, 3000, &eof);
			CHECK(strncmp(buf, "{\"ok\":true", 10) == 0);
			close(fd);
			ntfsmac_ctl_stop(c);
		} else {
			CHECK(c == NULL);
			CHECK(after.st_ino == before.st_ino && after.st_dev == before.st_dev);
		}
		if (other >= 0)
			close(other);
		for (k = 0; k < n; k++)
			close(fds[k]);
		unlink(path);
	}
}

/*
 * U-CTL-SOCK-08: the definition of the right is checked at start and before each request (M2).
 * The privileged requests arrive on the XPC door now, so the handler is called directly with
 * the XPC environment of a server that is running on the socket.
 */
static void test_right(void)
{
	srv v;
	ntfsmac_ctl_env xenv;
	ntfsmac_ctl_peer peer = good_peer();
	char reply[NTFSMAC_CTL_REPLY_MIN * 2];
	int calls;
	char req[256];

	srv_start(&v);
	CHECK(v.s.right_calls >= 1); /* at start */
	calls = v.s.right_calls;
	xenv = v.env;
	xenv.channel = NTFSMAC_CTL_CHAN_XPC;

	snprintf(req, sizeof req, "{\"cmd\":\"journal_clear\",\"bsd\":\"disk3s2\",\"confirm_label\":\"L\","
		 "\"confirm_serial\":\"00000001\",\"auth\":\"%s\"}", GOOD_AUTH);

	/* missing or wrong definition: refused, the form is not even verified */
	v.s.right_answer = NTFSMAC_CTL_SYS_NO;
	(void)ntfsmac_ctl_handle_line_env(&xenv, &v.ops, &v.o, &peer, req, strlen(req), reply,
					  sizeof reply);
	CHECK(strstr(reply, "\"reason\":\"authorization_right_invalid\"") != NULL);
	CHECK(v.s.right_calls > calls);
	CHECK_EQ_INT(v.s.authz_calls, 0);
	CHECK_EQ_INT(v.o.calls[NTFSMAC_CTL_CMD_JOURNAL_CLEAR], 0);

	/* it is read again for each request: fixed, the same request now passes */
	v.s.right_answer = NTFSMAC_CTL_SYS_YES;
	(void)ntfsmac_ctl_handle_line_env(&xenv, &v.ops, &v.o, &peer, req, strlen(req), reply,
					  sizeof reply);
	CHECK(strncmp(reply, "{\"ok\":true", 10) == 0);
	CHECK_EQ_INT(v.o.calls[NTFSMAC_CTL_CMD_JOURNAL_CLEAR], 1);

	/* plain requests do not depend on the right (and the XPC door does not serve them) */
	v.s.right_answer = NTFSMAC_CTL_SYS_NO;
	{
		char buf[512];
		bool eof;
		int fd = dial();

		send_str(fd, "{\"cmd\":\"list\"}\n", 15);
		slurp(fd, buf, sizeof buf, 1, 2000, &eof);
		CHECK(strncmp(buf, "{\"ok\":true", 10) == 0);
		close(fd);
	}
	(void)ntfsmac_ctl_handle_line_env(&xenv, &v.ops, &v.o, &peer, "{\"cmd\":\"list\"}", 14, reply,
					  sizeof reply);
	CHECK(strstr(reply, "\"reason\":\"wrong_channel\"") != NULL);
	ntfsmac_ctl_stop(v.ctl);
}

/* The real lookups, on facts a unit test can see: its own uid, pid and parent chain. */
static void test_real_sys(void)
{
	const ntfsmac_ctl_sys *sys = ntfsmac_ctl_sys_default();
	int sv[2];
	ntfsmac_ctl_peer p;
	ntfsmac_ctl_sys_real r;

	CHECK(sys != NULL && sys->peer_from_fd != NULL && sys->proc_parent != NULL);
	CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
	CHECK_EQ_INT(sys->peer_from_fd(sys->ctx, sv[0], &p), 0);
	CHECK_EQ_INT(p.uid, getuid());
	CHECK_EQ_INT(p.pid, getpid());
#if defined(__APPLE__)
	pid_t ppid = -1, pgid = -1;

	CHECK(p.has_audit_token);
	CHECK_EQ_INT(p.audit_token[5], (uint32_t)getpid()); /* pid is word 5 of audit_token_t */
	CHECK_EQ_INT(sys->proc_parent(sys->ctx, getpid(), &ppid, &pgid), NTFSMAC_CTL_PROC_OK);
	CHECK_EQ_INT(ppid, getppid());
	CHECK_EQ_INT(pgid, getpgrp());
	CHECK_EQ_INT(sys->proc_parent(sys->ctx, 0x7ffffff0, &ppid, &pgid), NTFSMAC_CTL_PROC_GONE);
#endif
	close(sv[0]);
	close(sv[1]);

	/* the right: a name that is not defined is never YES (NO on macOS, UNAVAILABLE elsewhere) */
	ntfsmac_ctl_sys_real_init(&r, "/unused", "org.ntfs-macos.test-no-such-right");
	CHECK(r.sys.right_definition != NULL);
	CHECK(r.sys.right_definition(r.sys.ctx) != NTFSMAC_CTL_SYS_YES);
#if defined(__APPLE__)
	CHECK_EQ_INT(r.sys.right_definition(r.sys.ctx), NTFSMAC_CTL_SYS_NO);
#else
	CHECK_EQ_INT(r.sys.right_definition(r.sys.ctx), NTFSMAC_CTL_SYS_UNAVAILABLE);
#endif

	/* the signature check cannot say without its requirement file: UNAVAILABLE, never YES */
	ntfsmac_ctl_sys_real_init(&r, "/nonexistent/ntfsmac-requirement", NTFSMAC_CTL_RIGHT_NAME);
	CHECK(r.sys.client_signed(r.sys.ctx, &p) != NTFSMAC_CTL_SYS_YES);
	p.has_audit_token = false;
	CHECK_EQ_INT(r.sys.client_signed(r.sys.ctx, &p), NTFSMAC_CTL_SYS_UNAVAILABLE);
}

/*
 * U-CTL-SOCK-09: the stale-socket decision (M4 F-06). The path is unlinked only when a second
 * lstat() still shows the same device and inode and a socket. A vanished path (ENOENT) needs no
 * unlink and bind() proceeds; any other lstat failure refuses.
 */
static ntfsmac_ctl_stale_stat st_of(dev_t d, ino_t i, mode_t m)
{
	ntfsmac_ctl_stale_stat s;

	memset(&s, 0, sizeof s);
	s.ok = true;
	s.dev = d;
	s.ino = i;
	s.mode = m;
	return s;
}

static void test_stale_decision(void)
{
	ntfsmac_ctl_stale_stat s;

	/* unchanged: remove */
	s = st_of(7, 42, S_IFSOCK | 0660);
	CHECK_EQ_INT(ntfsmac_ctl_stale_socket_decide(7, 42, &s), NTFSMAC_CTL_STALE_REMOVE);
	/* replaced by another socket (new inode), or on another device: refuse */
	s = st_of(7, 43, S_IFSOCK | 0660);
	CHECK_EQ_INT(ntfsmac_ctl_stale_socket_decide(7, 42, &s), NTFSMAC_CTL_STALE_REFUSE);
	s = st_of(8, 42, S_IFSOCK | 0660);
	CHECK_EQ_INT(ntfsmac_ctl_stale_socket_decide(7, 42, &s), NTFSMAC_CTL_STALE_REFUSE);
	/* same inode number but not a socket any more (regular file, symlink, directory) */
	s = st_of(7, 42, S_IFREG | 0644);
	CHECK_EQ_INT(ntfsmac_ctl_stale_socket_decide(7, 42, &s), NTFSMAC_CTL_STALE_REFUSE);
	s = st_of(7, 42, S_IFLNK | 0777);
	CHECK_EQ_INT(ntfsmac_ctl_stale_socket_decide(7, 42, &s), NTFSMAC_CTL_STALE_REFUSE);
	s = st_of(7, 42, S_IFDIR | 0755);
	CHECK_EQ_INT(ntfsmac_ctl_stale_socket_decide(7, 42, &s), NTFSMAC_CTL_STALE_REFUSE);
	/* second lstat() failed: ENOENT means gone (bind proceeds), anything else refuses */
	memset(&s, 0, sizeof s);
	s.err = ENOENT;
	CHECK_EQ_INT(ntfsmac_ctl_stale_socket_decide(7, 42, &s), NTFSMAC_CTL_STALE_GONE);
	s.err = EACCES;
	CHECK_EQ_INT(ntfsmac_ctl_stale_socket_decide(7, 42, &s), NTFSMAC_CTL_STALE_REFUSE);
	s.err = EIO;
	CHECK_EQ_INT(ntfsmac_ctl_stale_socket_decide(7, 42, &s), NTFSMAC_CTL_STALE_REFUSE);
	CHECK_EQ_INT(ntfsmac_ctl_stale_socket_decide(7, 42, NULL), NTFSMAC_CTL_STALE_REFUSE);
}

/*
 * U-CTL-SOCK-10: the takeover refuses when the path is replaced between the check and the unlink.
 * The env hook runs right after socket_in_use() and replaces the stale socket.
 */
static void make_stale_socket(void)
{
	struct sockaddr_un sa;
	int fd = socket(AF_UNIX, SOCK_STREAM, 0);

	memset(&sa, 0, sizeof sa);
	sa.sun_family = AF_UNIX;
	if (snprintf(sa.sun_path, sizeof sa.sun_path, "%s", path) >= (int)sizeof sa.sun_path) {
		CHECK(0); /* the test path does not fit a socket address */
		if (fd >= 0)
			close(fd);
		return;
	}
	unlink(path);
	CHECK(fd >= 0 && bind(fd, (struct sockaddr *)&sa, sizeof sa) == 0);
	close(fd); /* the file stays, nobody listens: a crashed daemon's leftover */
}

static int g_replace_with_socket;
static int g_hook_fd = -1;

static void hook_replace(void *ctx, const char *p)
{
	char tmp[sizeof(((struct sockaddr_un *)0)->sun_path)];

	(void)ctx;
	/* Make the replacement at a second name while the old socket still exists, then rename it
	 * over the path: the new object can never reuse the old inode number (ext4 can hand a
	 * freed number straight back), so the test always sees a different inode. */
	if (snprintf(tmp, sizeof tmp, "%s.new", p) >= (int)sizeof tmp) {
		fprintf(stderr, "hook_replace: path too long\n");
		return;
	}
	unlink(tmp);
	if (g_replace_with_socket) {
		struct sockaddr_un sa;

		g_hook_fd = socket(AF_UNIX, SOCK_STREAM, 0);
		memset(&sa, 0, sizeof sa);
		sa.sun_family = AF_UNIX;
		snprintf(sa.sun_path, sizeof sa.sun_path, "%s", tmp);
		if (bind(g_hook_fd, (struct sockaddr *)&sa, sizeof sa) != 0) /* another socket file */
			perror("bind");
	} else {
		int fd = open(tmp, O_CREAT | O_WRONLY, 0600);

		if (fd >= 0)
			close(fd);
	}
	if (rename(tmp, p) != 0)
		perror("rename");
}

static void test_replaced_during_takeover(void)
{
	int kind;

	for (kind = 0; kind < 2; kind++) {
		srv v;
		ntfsmac_ctl *out = (ntfsmac_ctl *)1;
		struct stat before, after;

		memset(&v, 0, sizeof v);
		fake_sys_init(&v.s, &v.sys);
		ntfsmac_ctl_replay_init(&v.replay);
		v.env.sys = &v.sys;
		v.env.replay = &v.replay;
		v.env.before_unlink = hook_replace;
		v.env.instance_lock_path = lockpath;
		v.ops = fake_ops();
		g_replace_with_socket = (kind == 0);
		make_stale_socket();
		CHECK(lstat(path, &before) == 0);
		CHECK_EQ_INT(ntfsmac_ctl_start_env(path, &v.ops, &v.o, &v.env, &out),
			     NTFSMAC_DMN_E_BUSY);
		CHECK(out == NULL);
		/* the replacement (made by the hook) is still there, not removed */
		CHECK(lstat(path, &after) == 0);
		CHECK(kind == 0 ? S_ISSOCK(after.st_mode) : S_ISREG(after.st_mode));
		CHECK(after.st_ino != before.st_ino || after.st_dev != before.st_dev);
		if (g_hook_fd >= 0)
			close(g_hook_fd);
		g_hook_fd = -1;
		unlink(path);
	}
}

/* U-CTL-SOCK-11: stop leaves a replacement of its socket file alone; a normal stop removes it. */
static void test_stop_removes_only_own(void)
{
	srv v;
	struct stat st;
	int fd;

	srv_start(&v);
	CHECK(lstat(path, &st) == 0);
	ntfsmac_ctl_stop(v.ctl);
	CHECK(lstat(path, &st) != 0 && errno == ENOENT); /* own file removed */

	srv_start(&v);
	CHECK(unlink(path) == 0);
	fd = open(path, O_CREAT | O_WRONLY, 0600); /* replaced by a regular file */
	CHECK(fd >= 0);
	close(fd);
	ntfsmac_ctl_stop(v.ctl);
	CHECK(lstat(path, &st) == 0 && S_ISREG(st.st_mode)); /* left alone */
	unlink(path);
}

int main(void)
{
	/* The test client writes to connections the server may close (oversize lines, refused
	 * peers, the DoS cases); a closed socket must fail the write, not kill the test. */
	signal(SIGPIPE, SIG_IGN);
	make_dir();
	test_start_stop();
	test_framing();
	test_limits();
	test_peer();
	test_dos();
	test_conn_bound();
	test_busy_no_refusal();
	test_flood_refused();
	test_socket_dir();
	test_socket_dir_create_and_swap();
	test_socket_dir_swap_before_bind();
	test_bind_fails();
	test_live_socket();
	test_live_socket_full_queue();
	test_full_queue_stale();
	test_right();
	test_real_sys();
	test_stale_decision();
	test_replaced_during_takeover();
	test_stop_removes_only_own();
	remove_dir();
	if (g_failures != 0) {
		fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	return 0;
}

/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Control socket of `ntfsmacd` (T-M4-04, docs/ARCHITECTURE.md section 3.4).
 *
 * Two layers:
 *   - ntfsmac_ctl_handle_line(): one request line in, one reply line out.
 *     No socket, no system call of its own; the gate, the parser and the
 *     peer checks of ADR-019 run here, then the operation is called.
 *   - the server: a Unix stream socket, an acceptor thread that only accepts
 *     into a bounded FIFO, and one serving thread, one connection at a time,
 *     with a deadline on every read and write. A peer that fails the gate is
 *     closed at once, before any byte is read, and a client that sends no
 *     byte within a second is dropped, so neither can hold the serving thread
 *     for long; a busy serving thread does not make the kernel refuse new
 *     clients (T-M7-34).
 *
 * Reply lines never contain a newline. The server adds one when it sends.
 */
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "ctl_priv.h"

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0 /* macOS: SO_NOSIGPIPE is set on the socket instead */
#endif

/* ------------------------------------------------------------------ */
/* Reply helpers                                                       */
/* ------------------------------------------------------------------ */

/* {"ok":false,"error":"<code>"} or, for a refusal, with ,"reason":"<id>". */
static void put_error(char *reply, size_t cap, ntfsmac_ctl_error e, int refusal)
{
	if (refusal >= 0 && refusal < (int)NTFSMAC_CTL_REFUSE_COUNT_)
		snprintf(reply, cap, "{\"ok\":false,\"error\":\"%s\",\"reason\":\"%s\"}",
			 ntfsmac_ctl_error_name(e),
			 ntfsmac_ctl_refusal_name((ntfsmac_ctl_refusal)refusal));
	else
		snprintf(reply, cap, "{\"ok\":false,\"error\":\"%s\"}", ntfsmac_ctl_error_name(e));
}

/* The status word is one of our fixed names, never a string from the request. */
static void put_failed(char *reply, size_t cap, ntfsmac_dmn_status st)
{
	snprintf(reply, cap, "{\"ok\":false,\"error\":\"%s\",\"status\":\"%s\"}",
		 ntfsmac_ctl_error_name(st == NTFSMAC_DMN_E_NOTIMPL ? NTFSMAC_CTL_ERR_NOT_IMPLEMENTED
								    : NTFSMAC_CTL_ERR_FAILED),
		 ntfsmac_dmn_status_name(st));
}

/* A reply must stay one line: an operation that wrote a newline gets a space instead. */
static void keep_one_line(char *reply, size_t cap)
{
	size_t i;

	reply[cap - 1] = '\0';
	for (i = 0; reply[i] != '\0'; i++)
		if (reply[i] == '\n' || reply[i] == '\r')
			reply[i] = ' ';
}

/* ------------------------------------------------------------------ */
/* Dispatch                                                            */
/* ------------------------------------------------------------------ */

static ntfsmac_dmn_status run_op(const ntfsmac_ctl_ops *ops, void *ctx,
				 const ntfsmac_ctl_peer *peer, const ntfsmac_ctl_request *req,
				 char *reply, size_t cap)
{
	switch (req->cmd) {
	case NTFSMAC_CTL_CMD_LIST:
		return ops->list ? ops->list(ctx, reply, cap) : NTFSMAC_DMN_E_NOTIMPL;
	case NTFSMAC_CTL_CMD_STATUS:
		return ops->status ? ops->status(ctx, req->bsd, reply, cap) : NTFSMAC_DMN_E_NOTIMPL;
	case NTFSMAC_CTL_CMD_MOUNT:
		return ops->mount ? ops->mount(ctx, req->bsd, req->read_only, reply, cap)
				  : NTFSMAC_DMN_E_NOTIMPL;
	case NTFSMAC_CTL_CMD_UNMOUNT:
		return ops->unmount ? ops->unmount(ctx, req->bsd, req->force, reply, cap)
				    : NTFSMAC_DMN_E_NOTIMPL;
	case NTFSMAC_CTL_CMD_DOCTOR:
		return ops->doctor ? ops->doctor(ctx, reply, cap) : NTFSMAC_DMN_E_NOTIMPL;
	case NTFSMAC_CTL_CMD_JOURNAL_CLEAR:
		return ops->journal_clear
			       ? ops->journal_clear(ctx, peer, req->bsd, req->confirm_label,
						    req->confirm_serial, reply, cap)
			       : NTFSMAC_DMN_E_NOTIMPL;
	case NTFSMAC_CTL_CMD_REPAIR:
		return ops->repair
			       ? ops->repair(ctx, peer, req->bsd,
					     req->action == NTFSMAC_CTL_REPAIR_CLEAR_DIRTY
						     ? "clear_dirty"
						     : "sync_mirror",
					     req->confirm_label, req->confirm_serial, reply, cap)
			       : NTFSMAC_DMN_E_NOTIMPL;
	default:
		return NTFSMAC_DMN_E_INVAL;
	}
}

static bool is_privileged(ntfsmac_ctl_cmd c)
{
	return c == NTFSMAC_CTL_CMD_JOURNAL_CLEAR || c == NTFSMAC_CTL_CMD_REPAIR;
}

ntfsmac_dmn_status ntfsmac_ctl_handle_line_env(const ntfsmac_ctl_env *env,
					       const ntfsmac_ctl_ops *ops, void *ctx,
					       const ntfsmac_ctl_peer *peer, const char *line,
					       size_t len, char *reply, size_t cap)
{
	ntfsmac_ctl_request req;
	ntfsmac_ctl_parse_result pr;
	ntfsmac_ctl_refusal refusal;
	ntfsmac_dmn_status st;

	if (reply == NULL || cap < NTFSMAC_CTL_REPLY_MIN)
		return NTFSMAC_DMN_E_INVAL;
	reply[0] = '\0';
	if (env == NULL || ops == NULL || peer == NULL || line == NULL) {
		put_error(reply, cap, NTFSMAC_CTL_ERR_INTERNAL, -1);
		return NTFSMAC_DMN_E_INVAL;
	}

	/* Gate: who may talk to the daemon at all. Before any parsing. */
	refusal = ntfsmac_ctl_check_peer_allowed(peer);
	if (refusal != NTFSMAC_CTL_PASS) {
		put_error(reply, cap, NTFSMAC_CTL_ERR_DENIED, (int)refusal);
		return NTFSMAC_DMN_E_DENIED;
	}

	pr = ntfsmac_ctl_parse_request(line, len, &req);
	if (pr != NTFSMAC_CTL_PARSE_OK) {
		ntfsmac_ctl_error e = pr == NTFSMAC_CTL_PARSE_TOO_LONG ? NTFSMAC_CTL_ERR_LINE_TOO_LONG
				    : pr == NTFSMAC_CTL_PARSE_UNKNOWN_COMMAND
					    ? NTFSMAC_CTL_ERR_UNKNOWN_COMMAND
				    : pr == NTFSMAC_CTL_PARSE_BAD_FIELD ? NTFSMAC_CTL_ERR_BAD_FIELD
									: NTFSMAC_CTL_ERR_BAD_JSON;

		put_error(reply, cap, e, -1);
		return NTFSMAC_DMN_E_INVAL;
	}

	/*
	 * The two channels serve disjoint sets (ADR-019 amendment 2026-11-16): the socket knows
	 * only the uid of its peer, so it never serves journal_clear and repair; the XPC service
	 * serves nothing else.
	 */
	if (is_privileged(req.cmd) != (env->channel == NTFSMAC_CTL_CHAN_XPC)) {
		put_error(reply, cap, NTFSMAC_CTL_ERR_DENIED, (int)NTFSMAC_CTL_REFUSE_WRONG_CHANNEL);
		return NTFSMAC_DMN_E_DENIED;
	}

	/* journal_clear and repair: checks 1 to 4 of ADR-019, before the operation. */
	if (is_privileged(req.cmd)) {
		refusal = ntfsmac_ctl_authorise_privileged(env, ops, ctx, peer, &req);
		if (refusal != NTFSMAC_CTL_PASS) {
			put_error(reply, cap, NTFSMAC_CTL_ERR_DENIED, (int)refusal);
			return NTFSMAC_DMN_E_DENIED;
		}
	}

	st = run_op(ops, ctx, peer, &req, reply, cap);
	keep_one_line(reply, cap);
	if (st == NTFSMAC_DMN_E_NOTIMPL) {
		put_failed(reply, cap, st); /* an operation that is not there has no reply of its own */
	} else if (reply[0] == '\0') {
		if (st == NTFSMAC_DMN_OK)
			snprintf(reply, cap, "{\"ok\":true}");
		else
			put_failed(reply, cap, st);
	}
	return st;
}

/* Process-wide environment for the public entry points. */
static ntfsmac_ctl_replay g_replay;
static pthread_once_t g_replay_once = PTHREAD_ONCE_INIT;

static void replay_once(void)
{
	ntfsmac_ctl_replay_init(&g_replay);
}

static ntfsmac_ctl_env default_env(void)
{
	ntfsmac_ctl_env e;

	memset(&e, 0, sizeof e); /* every field not set below is 0: the production value */
	pthread_once(&g_replay_once, replay_once);
	e.sys = ntfsmac_ctl_sys_default();
	e.replay = &g_replay;
	e.authz = ntfsmac_ctl_default_authz();
	e.channel = NTFSMAC_CTL_CHAN_SOCKET;
	e.before_unlink = NULL;
	e.before_unlink_ctx = NULL;
	return e;
}

/* The default environment of the other door: the XPC listener's, with the same replay table. */
ntfsmac_ctl_env ntfsmac_ctl_default_env_xpc(void)
{
	ntfsmac_ctl_env e = default_env();

	e.channel = NTFSMAC_CTL_CHAN_XPC;
	return e;
}

ntfsmac_ctl_env ntfsmac_ctl_default_env_socket(void)
{
	return default_env();
}

ntfsmac_dmn_status ntfsmac_ctl_handle_line(const ntfsmac_ctl_ops *ops, void *ctx,
					   const ntfsmac_ctl_peer *peer, const char *line,
					   size_t len, char *reply, size_t cap)
{
	ntfsmac_ctl_env env = default_env();

	return ntfsmac_ctl_handle_line_env(&env, ops, ctx, peer, line, len, reply, cap);
}

/* ------------------------------------------------------------------ */
/* Server                                                              */
/* ------------------------------------------------------------------ */

#define CONN_MAX_REQUESTS 8 /* the bounds of time are in ctl_priv.h */
#define LISTEN_BACKLOG SOMAXCONN

/* An accepted connection waiting for the serving thread. */
struct ctl_conn {
	int fd;
	long long accepted_ms;
};

/* A uid the full lookup refused, until `until_ms` (T-M7-34). */
struct ctl_refused_uid {
	uid_t uid;
	long long until_ms; /* 0: free slot */
};

struct ntfsmac_ctl {
	int listen_fd;
	int wake[2]; /* self-pipe: a byte on wake[1] ends the acceptor */
	pthread_t thread; /* serving */
	bool thread_started;
	pthread_t acceptor;
	bool acceptor_started;
	/* The FIFO from the acceptor to the serving thread and the refused-uid cache, under `mu`. */
	pthread_mutex_t mu;
	pthread_cond_t cv;
	bool sync_ready; /* mu and cv were initialised */
	bool stopping;   /* the serving thread ends when it sees this */
	struct ctl_conn fifo[NTFSMAC_CTL_FIFO_SLOTS];
	unsigned fifo_head, fifo_count;
	struct ctl_refused_uid refused[NTFSMAC_CTL_UID_CACHE_SLOTS];
	int lock_fd; /* the instance lock this server took itself, or -1 (T-M7-35) */
	bool lock_held; /* this process holds the instance lock (main's or lock_fd) */
	bool bound; /* our own bind() made the file at `path` */
	bool bound_id; /* bound_dev and bound_ino are those of the file our bind() made */
	dev_t bound_dev;
	ino_t bound_ino;
	char path[sizeof(((struct sockaddr_un *)0)->sun_path)];
	/*
	 * The directory of `path`, held open from the check on (T-M7-36): every later step on the
	 * socket's name is made relative to this descriptor without following a link, and the
	 * directory's name is checked to still name it, so a directory swapped in under the same
	 * name (its parent /var/run is writable by group daemon) is never acted on.
	 */
	char dirpath[sizeof(((struct sockaddr_un *)0)->sun_path)];
	const char *base; /* the last component of `path` */
	int dir_fd;
	dev_t dir_dev;
	ino_t dir_ino;
	const ntfsmac_ctl_ops *ops;
	void *ctx;
	ntfsmac_ctl_env env;
	char reply[NTFSMAC_CTL_REPLY_MAX];
};

static long long now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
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

static bool send_all(int fd, const char *buf, size_t len, long long deadline)
{
	while (len > 0) {
		ssize_t n = send(fd, buf, len, MSG_NOSIGNAL);

		if (n > 0) {
			buf += n;
			len -= (size_t)n;
			continue;
		}
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
			if (!wait_fd(fd, POLLOUT, deadline))
				return false;
			continue;
		}
		return false;
	}
	return true;
}

/* A reply has its own short bound, so that one that follows a slow operation can still go out. */
static bool send_reply(struct ntfsmac_ctl *c, int fd)
{
	size_t n = strlen(c->reply);

	c->reply[n] = '\n'; /* room: handle_line leaves at least one byte after the text */
	return send_all(fd, c->reply, n + 1, now_ms() + NTFSMAC_CTL_REPLY_SEND_MS);
}

/* ---- the refused-uid cache (T-M7-34); the caller holds c->mu ---- */

static bool uid_refused_locked(struct ntfsmac_ctl *c, uid_t uid, long long now)
{
	unsigned i;

	for (i = 0; i < NTFSMAC_CTL_UID_CACHE_SLOTS; i++)
		if (c->refused[i].until_ms > now && c->refused[i].uid == uid)
			return true;
	return false;
}

/* Record the answer of the full lookup: a refusal for a short time; an allowed uid is forgotten. */
static void uid_note(struct ntfsmac_ctl *c, uid_t uid, bool allowed)
{
	long long now = now_ms();
	unsigned i, slot = 0;

	pthread_mutex_lock(&c->mu);
	for (i = 0; i < NTFSMAC_CTL_UID_CACHE_SLOTS; i++) {
		if (c->refused[i].until_ms != 0 && c->refused[i].uid == uid) {
			c->refused[i].until_ms = 0;
		}
	}
	if (!allowed) {
		/* a free or expired slot, else the one that expires first */
		for (i = 0; i < NTFSMAC_CTL_UID_CACHE_SLOTS; i++) {
			if (c->refused[i].until_ms <= now) {
				slot = i;
				break;
			}
			if (c->refused[i].until_ms < c->refused[slot].until_ms)
				slot = i;
		}
		c->refused[slot].uid = uid;
		c->refused[slot].until_ms = now + NTFSMAC_CTL_UID_CACHE_MS;
	}
	pthread_mutex_unlock(&c->mu);
}

static void serve_connection(struct ntfsmac_ctl *c, int fd, long long accepted_ms)
{
	ntfsmac_ctl_peer peer;
	char buf[NTFSMAC_CTL_LINE_MAX + 1];
	size_t have = 0;
	/* The 5 s bound counts from the accept, not from the time spent in the FIFO (T-M7-34). */
	long long deadline = accepted_ms + (c->env.conn_deadline_ms != 0 ? c->env.conn_deadline_ms
									  : NTFSMAC_CTL_CONN_DEADLINE_MS);
	long long first_deadline = now_ms() + NTFSMAC_CTL_FIRST_BYTE_MS;
	long long t0;
	int requests = 0;
	bool eof = false;
	bool got_byte = false;
	bool allowed;

	if (first_deadline > deadline)
		first_deadline = deadline; /* waited in the FIFO: no more than the rest of the 5 s */
	if (now_ms() >= deadline)
		return; /* waited in the FIFO past the deadline: no request may start now */
	if (c->env.sys->peer_from_fd(c->env.sys->ctx, fd, &peer) != 0)
		return; /* cannot identify the peer: close without a word */
	/*
	 * Who may talk to the daemon at all. A peer that fails is closed now,
	 * before any byte is read or sent: it costs the serving thread nothing,
	 * and it learns nothing (handle_line applies the same gate again). The
	 * answer goes to the acceptor's cache, which closes further connections
	 * of a refused uid for a short time before they reach the FIFO; a client
	 * that is allowed but finds the daemon busy waits in the FIFO (up to its
	 * bound, then it is closed) and the CLI tries a refused connect again.
	 */
	allowed = ntfsmac_ctl_check_peer_allowed(&peer) == NTFSMAC_CTL_PASS;
	if (c->env.sys->peer_uid_from_fd != NULL)
		uid_note(c, peer.uid, allowed);
	if (!allowed)
		return;

	while (requests < CONN_MAX_REQUESTS) {
		/* cppcheck-suppress legacyUninitvar ; false positive: `have` bytes are valid, 0 reads nothing */
		char *nl = memchr(buf, '\n', have);
		size_t linelen;

		if (nl == NULL && have == sizeof buf) {
			put_error(c->reply, sizeof c->reply, NTFSMAC_CTL_ERR_LINE_TOO_LONG, -1);
			send_reply(c, fd);
			return; /* the rest of the stream cannot be trusted to be framed */
		}
		if (nl == NULL && !eof) {
			ssize_t n;

			/* Before the first byte only a short wait is allowed. */
			if (!wait_fd(fd, POLLIN, got_byte ? deadline : first_deadline))
				return; /* idle or slow client */
			n = recv(fd, buf + have, sizeof buf - have, 0);
			if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
				continue;
			if (n < 0)
				return;
			if (n == 0) {
				eof = true;
			} else {
				have += (size_t)n;
				got_byte = true;
			}
			continue;
		}
		if (nl == NULL) {
			if (have == 0)
				return; /* clean end of the stream */
			linelen = have; /* last request without a newline */
		} else {
			linelen = (size_t)(nl - buf);
		}

		/* A request read after the deadline (pipelined behind slow ones) is not run. */
		t0 = now_ms();
		if (t0 >= deadline)
			return;
		(void)ntfsmac_ctl_handle_line_env(&c->env, c->ops, c->ctx, &peer, buf, linelen,
						  c->reply, sizeof c->reply - 1);
		if (!send_reply(c, fd))
			return;
		requests++;
		/* One slow operation per connection: waits do not stack (T-M7-14). */
		if (now_ms() - t0 >= (long long)NTFSMAC_CTL_SLOW_REQUEST_MS)
			return;

		if (nl == NULL)
			return;
		have -= linelen + 1;
		memmove(buf, buf + linelen + 1, have);
	}
}

/* The serving thread: one connection of the FIFO at a time, until ntfsmac_ctl_stop(). */
static void *server_main(void *arg)
{
	struct ntfsmac_ctl *c = arg;

	for (;;) {
		struct ctl_conn conn;

		pthread_mutex_lock(&c->mu);
		while (c->fifo_count == 0 && !c->stopping)
			pthread_cond_wait(&c->cv, &c->mu);
		if (c->stopping) {
			pthread_mutex_unlock(&c->mu);
			break; /* ntfsmac_ctl_stop() closes what is still queued */
		}
		conn = c->fifo[c->fifo_head];
		c->fifo_head = (c->fifo_head + 1) % NTFSMAC_CTL_FIFO_SLOTS;
		c->fifo_count--;
		pthread_mutex_unlock(&c->mu);
		serve_connection(c, conn.fd, conn.accepted_ms);
		close(conn.fd);
	}
	return NULL;
}

/*
 * The acceptor: takes every connection off the kernel's queue at once, so a busy serving thread
 * does not make the kernel refuse new clients (on macOS a connect to a full queue fails with
 * ECONNREFUSED at once). A connection of a uid the full lookup refused a moment ago is closed
 * here; one that finds the FIFO full is closed too; every other one is queued with its accept
 * time. Nothing is read or sent here.
 */
static void *accept_main(void *arg)
{
	struct ntfsmac_ctl *c = arg;

	for (;;) {
		struct pollfd p[2];
		long long t;
		uid_t uid = 0;
		bool queued = false;
		int fd, r;

		p[0].fd = c->listen_fd;
		p[0].events = POLLIN;
		p[0].revents = 0;
		p[1].fd = c->wake[0];
		p[1].events = POLLIN;
		p[1].revents = 0;
		do
			r = poll(p, 2, -1);
		while (r < 0 && errno == EINTR);
		if (r < 0) {
			fprintf(stderr, "ntfsmacd: the control socket stops accepting: poll: %s\n",
				strerror(errno));
			break;
		}
		if (p[1].revents != 0)
			break;
		if (!(p[0].revents & POLLIN))
			continue;
		fd = accept(c->listen_fd, NULL, NULL);
		if (fd < 0) {
			if (errno == EMFILE || errno == ENFILE)
				(void)poll(&p[1], 1, 100); /* out of descriptors: back off, still wakeable */
			continue;
		}
		t = now_ms();
		(void)fcntl(fd, F_SETFD, FD_CLOEXEC);
		(void)fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
#if defined(SO_NOSIGPIPE)
		{
			int one = 1;

			(void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
		}
#endif
		if (c->env.sys->peer_uid_from_fd != NULL &&
		    c->env.sys->peer_uid_from_fd(c->env.sys->ctx, fd, &uid) != 0) {
			close(fd); /* no uid: the full lookup would fail too */
			continue;
		}
		pthread_mutex_lock(&c->mu);
		if (!(c->env.sys->peer_uid_from_fd != NULL && uid_refused_locked(c, uid, t)) &&
		    c->fifo_count < NTFSMAC_CTL_FIFO_SLOTS) {
			c->fifo[(c->fifo_head + c->fifo_count) % NTFSMAC_CTL_FIFO_SLOTS] =
				(struct ctl_conn){.fd = fd, .accepted_ms = t};
			c->fifo_count++;
			queued = true;
			pthread_cond_signal(&c->cv);
		}
		pthread_mutex_unlock(&c->mu);
		if (!queued)
			close(fd); /* refused a moment ago, or the FIFO is full */
	}
	return NULL;
}

/*
 * Is a daemon listening on the socket file at `path`? A second opinion only
 * (T-M7-35): on macOS a full accept queue refuses a connect with ECONNREFUSED,
 * exactly as a file left over from a crash does, so a refusal is taken for
 * "stale" only by a process that holds the instance lock. A connection, or
 * any answer other than ECONNREFUSED, means "do not touch it".
 */
static bool socket_in_use(const struct sockaddr_un *sa)
{
	int fd = socket(AF_UNIX, SOCK_STREAM, 0);
	bool in_use = true;

	if (fd < 0)
		return true;
	(void)fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
	if (connect(fd, (const struct sockaddr *)sa, sizeof *sa) != 0 && errno == ECONNREFUSED)
		in_use = false;
	close(fd);
	return in_use;
}

/*
 * The stale-socket decision, pure (no system call): `want_*` is the device and
 * inode of the socket that bind_socket() examined and found stale; `now` is the
 * result of a second lstat() of the same path, taken just before the unlink.
 *   - second lstat() failed with ENOENT: the name is gone, so there is nothing to
 *     remove; bind() may proceed (NTFSMAC_CTL_STALE_GONE). bind() fails by itself
 *     if something appeared in the meantime.
 *   - second lstat() failed for any other reason: refuse (fail closed).
 *   - not a socket any more, or another device or inode: the name was replaced
 *     after it was examined; refuse, and the caller leaves the path alone.
 *   - same device, same inode, still a socket: remove it.
 * This pins the decision to the object that was examined. It does not close the
 * window between this second lstat() and the unlink(): unlink() works on a name,
 * and POSIX has no way to unlink "this inode". Up to T-M7-36 the socket was in
 * /var/run, which is owned by root but writable by group daemon (gid 1), so a
 * process of that group could race the window, or replace the name later.
 * The socket now has a directory of its own, /var/run/ntfs-macos, checked at
 * start (root-owned, not a link, no group or other write bit) and held open:
 * the lookups, the unlink, the owner and the mode go through that descriptor
 * without following links, so only root can change a name the daemon acts on.
 * The name /var/run/ntfs-macos itself can still be renamed away and replaced
 * by group daemon, at start or later. The bind() also goes through the held
 * descriptor (T-M7-70, bind_in_dir()): a bind by the full path would resolve
 * the directory's name again, and a link put there would make root create the
 * socket in a directory that group daemon chose. The daemon then refuses to
 * start (the check, or the re-check of the directory's inode after the bind)
 * and removes the socket it made in the held directory, and the CLI, which
 * accepts only a root peer on the built-in path, sends nothing to a socket put
 * there by anyone else. What remains is a denial of the start.
 */
ntfsmac_ctl_stale_action ntfsmac_ctl_stale_socket_decide(dev_t want_dev, ino_t want_ino,
							 const ntfsmac_ctl_stale_stat *now)
{
	if (now == NULL)
		return NTFSMAC_CTL_STALE_REFUSE;
	if (!now->ok)
		return now->err == ENOENT ? NTFSMAC_CTL_STALE_GONE : NTFSMAC_CTL_STALE_REFUSE;
	if (!S_ISSOCK(now->mode) || now->dev != want_dev || now->ino != want_ino)
		return NTFSMAC_CTL_STALE_REFUSE;
	return NTFSMAC_CTL_STALE_REMOVE;
}

/* lstat() of the socket's name in its directory, into the plain-data form the pure decision takes. */
static ntfsmac_ctl_stale_stat stat_at(const struct ntfsmac_ctl *c)
{
	ntfsmac_ctl_stale_stat now;
	struct stat st;

	memset(&now, 0, sizeof now);
	now.ok = fstatat(c->dir_fd, c->base, &st, AT_SYMLINK_NOFOLLOW) == 0;
	if (now.ok) {
		now.dev = st.st_dev;
		now.ino = st.st_ino;
		now.mode = st.st_mode;
	} else {
		now.err = errno;
	}
	return now;
}

/*
 * Remove the socket file that our own bind() made, and only that one: the path must still
 * name the same socket inode that was recorded right after bind(). If the name was replaced
 * the replacement is left alone. The window between the lstat() and the unlink() stays (see
 * ntfsmac_ctl_stale_socket_decide()).
 */
static void unlink_own_socket(const struct ntfsmac_ctl *c)
{
	ntfsmac_ctl_stale_stat now;

	if (!c->bound || !c->bound_id || c->dir_fd < 0)
		return; /* not our file, or its identity is unknown: fail closed */
	now = stat_at(c);
	if (ntfsmac_ctl_stale_socket_decide(c->bound_dev, c->bound_ino, &now) ==
	    NTFSMAC_CTL_STALE_REMOVE)
		(void)unlinkat(c->dir_fd, c->base, 0);
}

/*
 * Open the directory that holds the socket and keep it open (c->dir_fd). With `check`
 * (T-M7-36) it must be a real directory, opened without following a link, owned by `owner`,
 * with no group or other write bit, or the start is refused (E_DENIED): whoever could write it
 * could replace the socket's name. With `create` it is made first (mkdir 0755; EEXIST is fine,
 * the daemon makes it at every start because /var/run is emptied at boot), and its mode is set
 * to 0755 through the descriptor whenever it differs (the daemon's umask is 077; a crash right
 * after a mkdir must not leave it 0700 for ever, and clients need to search it). E_IO when it
 * cannot be made, opened or examined.
 */
static ntfsmac_dmn_status open_socket_dir(struct ntfsmac_ctl *c, bool check, bool create,
					  uid_t owner)
{
	const char *slash = strrchr(c->path, '/');
	struct stat st;
	size_t n;
	int flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC;

	if (slash == NULL) {
		if (check)
			return NTFSMAC_DMN_E_DENIED; /* a relative name: its directory is unknown here */
		memcpy(c->dirpath, ".", 2);
		c->base = c->path;
	} else {
		n = slash == c->path ? 1 : (size_t)(slash - c->path);
		memcpy(c->dirpath, c->path, n);
		c->dirpath[n] = '\0';
		c->base = slash + 1;
	}
	if (create) {
		if (mkdir(c->dirpath, 0755) != 0 && errno != EEXIST) {
			fprintf(stderr, "ntfsmacd: cannot create %s: %s\n", c->dirpath, strerror(errno));
			return NTFSMAC_DMN_E_IO;
		}
		if (c->env.after_mkdir != NULL)
			c->env.after_mkdir(c->env.seam_ctx, c->dirpath);
	}
	if (check)
		flags |= O_NOFOLLOW;
	c->dir_fd = open(c->dirpath, flags);
	if (c->dir_fd < 0) {
		int e = errno;

		fprintf(stderr, "ntfsmacd: %s cannot be opened as a directory: %s\n", c->dirpath,
			strerror(e));
		return check && (e == ELOOP || e == ENOTDIR) ? NTFSMAC_DMN_E_DENIED : NTFSMAC_DMN_E_IO;
	}
	if (fstat(c->dir_fd, &st) != 0 || !S_ISDIR(st.st_mode))
		return NTFSMAC_DMN_E_IO;
	c->dir_dev = st.st_dev;
	c->dir_ino = st.st_ino;
	if (check && (st.st_uid != owner || (st.st_mode & (S_IWGRP | S_IWOTH)) != 0)) {
		fprintf(stderr, "ntfsmacd: %s is not a directory owned by uid %u that only its owner may "
				"write; not starting\n",
			c->dirpath, (unsigned)owner);
		return NTFSMAC_DMN_E_DENIED;
	}
	if (create && (st.st_mode & 07777) != 0755 && fchmod(c->dir_fd, 0755) != 0) {
		fprintf(stderr, "ntfsmacd: cannot set the mode of %s to 0755: %s\n", c->dirpath,
			strerror(errno));
		return NTFSMAC_DMN_E_IO;
	}
	return NTFSMAC_DMN_OK;
}

/*
 * After the owner and the mode are set: the name of the directory still names the directory
 * that was checked and is held open, and the socket's name in it is still the socket our bind()
 * made. Otherwise the directory was swapped while the daemon set up the socket: refuse.
 */
static bool socket_still_ours(const struct ntfsmac_ctl *c)
{
	ntfsmac_ctl_stale_stat now = stat_at(c);
	struct stat d;

	if (!now.ok || !S_ISSOCK(now.mode) || now.dev != c->bound_dev || now.ino != c->bound_ino)
		return false;
	return lstat(c->dirpath, &d) == 0 && S_ISDIR(d.st_mode) && d.st_dev == c->dir_dev &&
	       d.st_ino == c->dir_ino;
}

/* fchmodat() without following a link; the portable build falls back where the flag is refused. */
static int chmod_nofollow(int dfd, const char *name, mode_t mode)
{
	if (fchmodat(dfd, name, mode, AT_SYMLINK_NOFOLLOW) == 0)
		return 0;
#if !defined(__APPLE__)
	if (errno == EOPNOTSUPP || errno == ENOTSUP)
		return fchmodat(dfd, name, mode, 0); /* Linux: no mode on a link; the name was checked */
#endif
	return -1;
}

/*
 * T-M7-70: a Unix socket bound in the held directory (c->dir_fd) by its name alone, never by the
 * full path, which would resolve the directory's name again. macOS has no bindat() and the working
 * directory is process wide (the daemon has threads by now), so a short child changes to the held
 * directory, binds the relative name and passes the bound socket back over a socket pair
 * (SCM_RIGHTS). The child only makes async-signal-safe calls and ends at once (no exec, so the
 * descriptors it inherits go with it). Returns the socket (close-on-exec, not yet listening), or
 * -1 with errno set (the bind's errno when the child's bind failed).
 */
static int bind_in_dir(const struct ntfsmac_ctl *c)
{
	struct sockaddr_un rel;
	union {
		struct cmsghdr h;
		char buf[CMSG_SPACE(sizeof(int))];
	} ctl;
	struct msghdr msg;
	struct cmsghdr *cm;
	struct iovec iov;
	int sp[2], err = 0, fd = -1, wst;
	size_t n = strlen(c->base);
	ssize_t got;
	pid_t pid;

	if (n == 0 || n >= sizeof rel.sun_path) {
		errno = ENAMETOOLONG;
		return -1;
	}
	memset(&rel, 0, sizeof rel);
	rel.sun_family = AF_UNIX;
	memcpy(rel.sun_path, c->base, n + 1);
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sp) != 0)
		return -1;
	/* another thread's posix_spawn() or fork()+exec() must not inherit either end */
	(void)fcntl(sp[0], F_SETFD, FD_CLOEXEC);
	(void)fcntl(sp[1], F_SETFD, FD_CLOEXEC);
	memset(&ctl, 0, sizeof ctl);
	memset(&msg, 0, sizeof msg);
	iov.iov_base = &err;
	iov.iov_len = sizeof err;
	msg.msg_iov = &iov;
	msg.msg_iovlen = 1;
	pid = fork();
	if (pid < 0) {
		err = errno;
		(void)close(sp[0]);
		(void)close(sp[1]);
		errno = err;
		return -1;
	}
	if (pid == 0) {
		/* the child: async-signal-safe calls only */
		int s = socket(AF_UNIX, SOCK_STREAM, 0);

		if (s < 0 || fchdir(c->dir_fd) != 0 || bind(s, (struct sockaddr *)&rel, sizeof rel) != 0) {
			err = errno != 0 ? errno : EIO;
		} else {
			msg.msg_control = ctl.buf;
			msg.msg_controllen = sizeof ctl.buf;
			cm = CMSG_FIRSTHDR(&msg);
			cm->cmsg_level = SOL_SOCKET;
			cm->cmsg_type = SCM_RIGHTS;
			cm->cmsg_len = CMSG_LEN(sizeof(int));
			memcpy(CMSG_DATA(cm), &s, sizeof s);
		}
		_exit(sendmsg(sp[1], &msg, 0) == (ssize_t)sizeof err ? 0 : 1);
	}
	(void)close(sp[1]);
	msg.msg_control = ctl.buf;
	msg.msg_controllen = sizeof ctl.buf;
	do
		got = recvmsg(sp[0], &msg, 0);
	while (got < 0 && errno == EINTR);
	if (got == (ssize_t)sizeof err) {
		for (cm = CMSG_FIRSTHDR(&msg); cm != NULL; cm = CMSG_NXTHDR(&msg, cm))
			if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS &&
			    cm->cmsg_len == CMSG_LEN(sizeof(int)))
				memcpy(&fd, CMSG_DATA(cm), sizeof fd);
	} else {
		err = EIO;
	}
	(void)close(sp[0]);
	while (waitpid(pid, &wst, 0) < 0 && errno == EINTR)
		;
	if (fd < 0) {
		errno = err != 0 ? err : EIO;
		return -1;
	}
	(void)fcntl(fd, F_SETFD, FD_CLOEXEC);
	return fd;
}

/* Bind with mode 0660 and, as root, group staff (section 3.4). */
static ntfsmac_dmn_status bind_socket(struct ntfsmac_ctl *c)
{
	struct sockaddr_un sa;
	struct stat st;

	memset(&sa, 0, sizeof sa);
	sa.sun_family = AF_UNIX;
	memcpy(sa.sun_path, c->path, strlen(c->path) + 1);

	if (fstatat(c->dir_fd, c->base, &st, AT_SYMLINK_NOFOLLOW) == 0) {
		if (!S_ISSOCK(st.st_mode))
			return NTFSMAC_DMN_E_IO; /* never remove something that is not our socket */
		/* Without the instance lock a refused connect may be a live daemon with a full queue. */
		if (!c->lock_held || socket_in_use(&sa))
			return NTFSMAC_DMN_E_BUSY; /* another daemon is running: do not take over */
		/* Pin the decision to the inode that was examined (M4 F-06). */
		{
			ntfsmac_ctl_stale_stat now;

			if (c->env.before_unlink != NULL)
				c->env.before_unlink(c->env.before_unlink_ctx, c->path);
			now = stat_at(c);
			switch (ntfsmac_ctl_stale_socket_decide(st.st_dev, st.st_ino, &now)) {
			case NTFSMAC_CTL_STALE_REMOVE:
				if (unlinkat(c->dir_fd, c->base, 0) != 0)
					return NTFSMAC_DMN_E_IO;
				break;
			case NTFSMAC_CTL_STALE_GONE:
				break; /* already gone: nothing to remove, bind() follows */
			case NTFSMAC_CTL_STALE_REFUSE:
			default:
				if (!now.ok)
					fprintf(stderr,
						"ntfsmacd: %s cannot be examined again (%s); not starting, "
						"path left untouched\n",
						c->path, strerror(now.err));
				else
					fprintf(stderr,
						"ntfsmacd: %s was replaced (different inode or type) while "
						"it was examined; not starting, path left untouched\n",
						c->path);
				return NTFSMAC_DMN_E_BUSY;
			}
		}
	}
	if (c->env.before_bind != NULL)
		c->env.before_bind(c->env.seam_ctx, c->path);

	/*
	 * No umask change: it is process wide, and other threads may be running.
	 * It is not needed either. A socket that is bound but not yet listening
	 * refuses every connect(), so nobody can connect while the file still has
	 * the mode the umask gave it. The owner and the mode are set first and
	 * listen() comes last; chown comes before chmod so that the group never
	 * gets access under a wrong owner. Both go through the directory's
	 * descriptor and never follow a link (T-M7-36), and the result is checked
	 * again before listen(). The bind itself is made in that directory too
	 * (T-M7-70, bind_in_dir()).
	 */
	c->listen_fd = bind_in_dir(c);
	if (c->listen_fd < 0)
		return NTFSMAC_DMN_E_IO;
	(void)fcntl(c->listen_fd, F_SETFL, fcntl(c->listen_fd, F_GETFL) | O_NONBLOCK);
	c->bound = true;
	{
		/* the identity of the file our own bind() made; stop and failure unlink only that */
		ntfsmac_ctl_stale_stat mine = stat_at(c);

		if (!mine.ok || !S_ISSOCK(mine.mode)) {
			/* not in the directory that was checked: leave it */
			fprintf(stderr, "ntfsmacd: the socket bound at %s is not in the directory that "
					"was checked (was the directory replaced?); not starting\n",
				c->path);
			return NTFSMAC_DMN_E_IO;
		}
		c->bound_dev = mine.dev;
		c->bound_ino = mine.ino;
		c->bound_id = true;
	}
	if (c->env.after_bind != NULL)
		c->env.after_bind(c->env.seam_ctx, c->path);
	if (geteuid() == 0) {
		struct group *gr = getgrnam("staff");

		if (gr == NULL ||
		    fchownat(c->dir_fd, c->base, 0, gr->gr_gid, AT_SYMLINK_NOFOLLOW) != 0)
			return NTFSMAC_DMN_E_IO;
	}
	if (chmod_nofollow(c->dir_fd, c->base, 0660) != 0)
		return NTFSMAC_DMN_E_IO;
	if (!socket_still_ours(c)) {
		fprintf(stderr, "ntfsmacd: %s or its directory was replaced while the socket was set "
				"up; not starting\n",
			c->path);
		return NTFSMAC_DMN_E_DENIED;
	}
	if (listen(c->listen_fd, LISTEN_BACKLOG) != 0)
		return NTFSMAC_DMN_E_IO;
	return NTFSMAC_DMN_OK;
}

ntfsmac_dmn_status ntfsmac_ctl_start_env(const char *socket_path, const ntfsmac_ctl_ops *ops,
					 void *ctx, const ntfsmac_ctl_env *env,
					 ntfsmac_ctl **out)
{
	struct ntfsmac_ctl *c;
	ntfsmac_dmn_status st;

	if (out != NULL)
		*out = NULL;
	if (socket_path == NULL || ops == NULL || env == NULL || env->sys == NULL ||
	    env->sys->peer_from_fd == NULL || env->replay == NULL || out == NULL ||
	    strlen(socket_path) >= sizeof c->path)
		return NTFSMAC_DMN_E_INVAL;

	c = calloc(1, sizeof *c);
	if (c == NULL)
		return NTFSMAC_DMN_E_IO;
	c->listen_fd = -1;
	c->lock_fd = -1;
	c->dir_fd = -1;
	c->wake[0] = c->wake[1] = -1;
	memcpy(c->path, socket_path, strlen(socket_path) + 1);
	c->ops = ops;
	c->ctx = ctx;
	c->env = *env;
	c->env.channel = NTFSMAC_CTL_CHAN_SOCKET; /* the socket never serves the privileged requests */

	if (pipe(c->wake) != 0) {
		st = NTFSMAC_DMN_E_IO;
		goto fail;
	}
	(void)fcntl(c->wake[0], F_SETFD, FD_CLOEXEC);
	(void)fcntl(c->wake[1], F_SETFD, FD_CLOEXEC);
	/* The socket's directory, before anything is made in it (T-M7-36). */
	if (env->dir_check)
		st = open_socket_dir(c, true, env->dir_create, env->dir_owner);
	else if (strcmp(c->path, NTFSMAC_CTL_SOCKET_PATH) == 0)
		st = open_socket_dir(c, true, true, 0);
	else
		st = open_socket_dir(c, geteuid() == 0, false, 0);
	if (st != NTFSMAC_DMN_OK)
		goto fail;
	if (pthread_mutex_init(&c->mu, NULL) != 0) {
		st = NTFSMAC_DMN_E_IO;
		goto fail;
	}
	if (pthread_cond_init(&c->cv, NULL) != 0) {
		pthread_mutex_destroy(&c->mu);
		st = NTFSMAC_DMN_E_IO;
		goto fail;
	}
	c->sync_ready = true;
	/* One daemon per machine (T-M7-35): the lock, not a connect, says whether another runs. */
	if (env->instance_lock_held) {
		c->lock_held = true;
	} else if (env->instance_lock_path != NULL) {
		st = ntfsmac_instance_lock(env->instance_lock_path, &c->lock_fd);
		if (st != NTFSMAC_DMN_OK)
			goto fail; /* E_BUSY: another server holds it; the path is not touched */
		c->lock_held = true;
	}
	st = bind_socket(c);
	if (st != NTFSMAC_DMN_OK)
		goto fail;
	if (pthread_create(&c->thread, NULL, server_main, c) != 0) {
		st = NTFSMAC_DMN_E_IO;
		goto fail;
	}
	c->thread_started = true;
	if (pthread_create(&c->acceptor, NULL, accept_main, c) != 0) {
		st = NTFSMAC_DMN_E_IO;
		goto fail;
	}
	c->acceptor_started = true;
	/*
	 * Say it early if the right is not set up: every privileged request is
	 * refused for that reason (each one checks again), the rest still works. Under ROOT_PEER
	 * (check 4 does not use the right) there is nothing to say.
	 */
	if (env->authz == NTFSMAC_CTL_AUTHZ_EXTERNAL_FORM &&
	    (env->sys->right_definition == NULL ||
	     env->sys->right_definition(env->sys->ctx) != NTFSMAC_CTL_SYS_YES))
		fprintf(stderr, "ntfsmacd: the right %s is missing or not as intended; "
				"journal_clear and repair are refused until it is installed\n",
			NTFSMAC_CTL_RIGHT_NAME);
	*out = c;
	return NTFSMAC_DMN_OK;

fail:
	if (c->thread_started) {
		pthread_mutex_lock(&c->mu);
		c->stopping = true;
		pthread_cond_broadcast(&c->cv);
		pthread_mutex_unlock(&c->mu);
		pthread_join(c->thread, NULL);
	}
	if (c->sync_ready) {
		pthread_cond_destroy(&c->cv);
		pthread_mutex_destroy(&c->mu);
	}
	if (c->listen_fd >= 0)
		close(c->listen_fd);
	unlink_own_socket(c); /* never remove a file that our own bind did not make */
	if (c->wake[0] >= 0)
		close(c->wake[0]);
	if (c->wake[1] >= 0)
		close(c->wake[1]);
	if (c->lock_fd >= 0)
		close(c->lock_fd);
	if (c->dir_fd >= 0)
		close(c->dir_fd);
	free(c);
	return st;
}

ntfsmac_dmn_status ntfsmac_ctl_start(const char *socket_path, const ntfsmac_ctl_ops *ops,
				     void *ctx, ntfsmac_ctl **out)
{
	ntfsmac_ctl_env env = default_env();

	return ntfsmac_ctl_start_env(socket_path, ops, ctx, &env, out);
}

/*
 * Stop order (T-M7-34): the byte on the self-pipe ends the acceptor, which is joined first, so
 * nothing new reaches the FIFO; the connections still queued are closed without a word; then the
 * serving thread, woken by `stopping`, is joined (after the connection it serves, if any, ends
 * within its bound).
 */
void ntfsmac_ctl_stop(ntfsmac_ctl *c)
{
	char b = 'x';

	if (c == NULL)
		return;
	if (c->acceptor_started) {
		if (write(c->wake[1], &b, 1) < 0) {
			/* the pipe is ours and open; a failure here would leave join waiting */
			abort();
		}
		pthread_join(c->acceptor, NULL);
	}
	if (c->thread_started) {
		pthread_mutex_lock(&c->mu);
		c->stopping = true;
		while (c->fifo_count > 0) {
			close(c->fifo[c->fifo_head].fd);
			c->fifo_head = (c->fifo_head + 1) % NTFSMAC_CTL_FIFO_SLOTS;
			c->fifo_count--;
		}
		pthread_cond_broadcast(&c->cv);
		pthread_mutex_unlock(&c->mu);
		pthread_join(c->thread, NULL);
	}
	pthread_cond_destroy(&c->cv);
	pthread_mutex_destroy(&c->mu);
	close(c->listen_fd);
	unlink_own_socket(c); /* a replacement of the file is left alone */
	close(c->wake[0]);
	close(c->wake[1]);
	if (c->lock_fd >= 0)
		close(c->lock_fd); /* the lock goes with the descriptor; the file stays */
	if (c->dir_fd >= 0)
		close(c->dir_fd);
	free(c);
}

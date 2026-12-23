/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_DAEMON_QBOUNDED_H
#define NTFSMAC_DAEMON_QBOUNDED_H

/*
 * A synchronous call onto a serial dispatch queue with a time bound (T-M7-14). The control socket
 * has one server thread, so a request must not wait without limit for a queue that a long job
 * holds (the journal queue during a repair, for example). macOS only (libdispatch).
 */

#if defined(__APPLE__)
#include <dispatch/dispatch.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum ntfsmac_qcall {
	NTFSMAC_QCALL_DONE,      /* `fn` ran, and its copy was written back to `arg` */
	NTFSMAC_QCALL_LATE,      /* not finished in time: it runs, or it will run, on the copy */
	NTFSMAC_QCALL_NOT_QUEUED /* no memory or a bad argument: `fn` never runs */
} ntfsmac_qcall;

/*
 * Run `fn` on `q` on a private copy of the `size` bytes at `arg`, and wait at most `ms` for it.
 * Only DONE changes `arg`. After LATE the queue frees the copy when `fn` has run on it. So `fn`
 * must not use pointers into the caller's stack: everything it reads or writes is in the `size`
 * bytes. A caller must not take NOT_QUEUED for LATE: it would report work that is never done.
 */
ntfsmac_qcall ntfsmac_queue_call_bounded(dispatch_queue_t q, void *arg, size_t size, void (*fn)(void *),
					 unsigned ms);

#ifdef __cplusplus
}
#endif

#endif /* __APPLE__ */

#endif /* NTFSMAC_DAEMON_QBOUNDED_H */

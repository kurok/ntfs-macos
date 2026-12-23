/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_COMMON_MONO_H
#define NTFSMAC_COMMON_MONO_H

/*
 * The clock of every time limit, the pause and the wait for a descriptor of the daemon and the CLI (T-M7-102).
 *
 * The clock is CLOCK_MONOTONIC: a change of the date does not move it. On macOS it goes on while the system
 * sleeps, on Linux it does not. Times are uint64_t: compare a deadline before you subtract from it.
 *
 * All three may be called in a child between fork() and exec(): each is one system call in a loop, with no lock,
 * no memory and no log.
 *
 * Static inline functions in a header, as devread.h: the VM scripts that compile the daemon by hand have their
 * own source lists. Include it after what asks for POSIX (posix.h, or _GNU_SOURCE in the files that need it).
 */

#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

static inline uint64_t ntfsmac_mono_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* Never shorter than `ms`: a signal does not end it. A wait that something must end early needs a loop of its own. */
static inline void ntfsmac_sleep_ms(unsigned ms)
{
	struct timespec ts;

	ts.tv_sec = (time_t)(ms / 1000u);
	ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
	while (nanosleep(&ts, &ts) != 0 && errno == EINTR)
		;
}

/* True when `fd` has one of `events`, an error or a hang-up; false at `deadline` (ntfsmac_mono_ms()) or on an error. */
static inline bool ntfsmac_wait_fd(int fd, short events, uint64_t deadline)
{
	for (;;) {
		uint64_t now = ntfsmac_mono_ms();
		struct pollfd p = {.fd = fd, .events = events, .revents = 0};
		int r;

		if (now >= deadline)
			return false;
		r = poll(&p, 1, deadline - now > INT_MAX ? INT_MAX : (int)(deadline - now));
		if (r >= 0 || errno != EINTR)
			return r > 0;
	}
}

#endif /* NTFSMAC_COMMON_MONO_H */

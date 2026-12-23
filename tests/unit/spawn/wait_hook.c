/* SPDX-License-Identifier: GPL-2.0-or-later */
#if defined(__APPLE__)
#if !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif
#elif !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1 /* RTLD_NEXT */
#endif
#include "wait_hook.h"

#include <dlfcn.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>

pid_t g_wait_away;

static bool away(pid_t pid)
{
	return pid > 1 && (g_wait_away == -1 || g_wait_away == pid);
}

/* Set the function pointer at `fn` to the system's function `name`, which this file hides. */
static void next(const char *name, void *fn)
{
	void *p = dlsym(RTLD_NEXT, name);

	if (p == NULL) {
		fprintf(stderr, "wait_hook: no %s\n", name);
		abort();
	}
	memcpy(fn, &p, sizeof(p));
}

pid_t waitpid(pid_t pid, int *status, int options)
{
	pid_t (*real)(pid_t, int *, int);

	next("waitpid", &real);
	if (away(pid)) {
		errno = ECHILD;
		return -1;
	}
	return real(pid, status, options);
}

int waitid(idtype_t type, id_t id, siginfo_t *si, int options)
{
	int (*real)(idtype_t, id_t, siginfo_t *, int);

	next("waitid", &real);
	if (type == P_PID && away((pid_t)id)) {
		errno = ECHILD;
		return -1;
	}
	return real(type, id, si, options);
}

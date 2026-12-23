/* SPDX-License-Identifier: GPL-2.0-or-later */
#if defined(__APPLE__)
#if !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif
#elif !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1 /* RTLD_NEXT */
#endif
#include "proc_hook.h"

#include <dlfcn.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

proc_hook_fn g_proc_hook;
bool (*g_proc_mine)(pid_t pid);

#if defined(__APPLE__)
#define GONE ESRCH
#else
#define GONE ENOENT /* no folder in /proc */
#endif

/* True when the hook wants the question to fail; errno is then set. */
static int fails(proc_ask what, pid_t pid)
{
	static _Thread_local bool in_mine; /* g_proc_mine() asks too, on Linux with the same opendir() */
	int e;

	if (in_mine)
		return 0;
	e = g_proc_hook != NULL ? g_proc_hook(what, pid) : 0;
	if (e == 0 && what == PROC_ASK_FDS_SIZE && g_proc_mine != NULL) {
		in_mine = true;
		if (!g_proc_mine(pid))
			e = GONE;
		in_mine = false;
	}
	if (e != 0)
		errno = e;
	return e != 0;
}

/* Set the function pointer at `fn` to the system's function `name`, which this file hides. */
static void next(const char *name, void *fn)
{
	void *p = dlsym(RTLD_NEXT, name);

	if (p == NULL) {
		fprintf(stderr, "proc_hook: no %s\n", name);
		abort();
	}
	memcpy(fn, &p, sizeof(p)); /* C has no cast from an object pointer to a function pointer */
}

#if defined(__APPLE__)

#include <libproc.h>

int proc_listpids(uint32_t type, uint32_t typeinfo, void *buffer, int buffersize)
{
	int (*real)(uint32_t, uint32_t, void *, int);

	next("proc_listpids", &real);
	if (fails(buffer == NULL ? PROC_ASK_PIDS_SIZE : PROC_ASK_PIDS, 0))
		return 0;
	return real(type, typeinfo, buffer, buffersize);
}

int proc_listchildpids(pid_t ppid, void *buffer, int buffersize)
{
	int (*real)(pid_t, void *, int);

	next("proc_listchildpids", &real);
	if (fails(PROC_ASK_KIDS, ppid))
		return 0;
	return real(ppid, buffer, buffersize);
}

int proc_pidinfo(int pid, int flavor, uint64_t arg, void *buffer, int buffersize)
{
	int (*real)(int, int, uint64_t, void *, int);

	next("proc_pidinfo", &real);
	if (flavor == PROC_PIDLISTFDS && fails(buffer == NULL ? PROC_ASK_FDS_SIZE : PROC_ASK_FDS, pid))
		return 0;
	return real(pid, flavor, arg, buffer, buffersize);
}

int proc_pidfdinfo(int pid, int fd, int flavor, void *buffer, int buffersize)
{
	int (*real)(int, int, int, void *, int);

	next("proc_pidfdinfo", &real);
	if (fails(PROC_ASK_FD, pid))
		return 0;
	return real(pid, fd, flavor, buffer, buffersize);
}

int proc_pidpath(int pid, void *buffer, uint32_t buffersize)
{
	int (*real)(int, void *, uint32_t);

	next("proc_pidpath", &real);
	if (fails(PROC_ASK_EXE, pid))
		return 0;
	return real(pid, buffer, buffersize);
}

#else

#include <dirent.h>

DIR *opendir(const char *name)
{
	DIR *(*real)(const char *);
	int pid = 0, end = 0;

	next("opendir", &real);
	if (strcmp(name, "/proc") == 0) {
		if (fails(PROC_ASK_PIDS_SIZE, 0))
			return NULL;
	} else if (sscanf(name, "/proc/%d/fd%n", &pid, &end) == 1 && end > 0 && name[end] == '\0') {
		if (fails(PROC_ASK_FDS_SIZE, (pid_t)pid))
			return NULL;
	}
	return real(name);
}

#endif

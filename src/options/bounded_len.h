/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_OPTIONS_BOUNDED_LEN_H
#define NTFSMAC_OPTIONS_BOUNDED_LEN_H

#include <string.h>

/* The length of `s`, or `max` when the first `max` bytes hold no NUL (strnlen(), which is not in C17). */
static inline size_t bounded_len(const char *s, size_t max)
{
	const char *p = memchr(s, '\0', max);

	return p != NULL ? (size_t)(p - s) : max;
}

#endif /* NTFSMAC_OPTIONS_BOUNDED_LEN_H */

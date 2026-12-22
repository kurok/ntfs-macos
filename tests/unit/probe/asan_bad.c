/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * asan_bad.c - reads one byte behind a heap block, for test_asan_reports.py. Built only with
 * AddressSanitizer, which ends the program with a report.
 */
#include <stdlib.h>

int main(void)
{
	volatile size_t i = 8; /* volatile: the compiler must neither see the overrun nor remove the read */
	volatile char *p = malloc(8);
	char c;

	if (p == NULL)
		return 2;
	c = p[i];
	free((void *)p);
	return c == 0 ? 0 : 3;
}

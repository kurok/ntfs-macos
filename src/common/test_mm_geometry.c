/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-MM-GEOM-01 (T-M7-110): what the probe and volmark take from one place (mftmirr.c), beside the rule
 * itself: how many records the rule reads, and whether the volume fits the device.
 */
#include "mftmirr.h"

#include <stdio.h>

static int failures;

#define CHECK(cond)                                                                      \
	do {                                                                             \
		if (!(cond)) {                                                           \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
			failures++;                                                      \
		}                                                                        \
	} while (0)

static uint32_t records(uint32_t cluster, uint32_t record)
{
	ntfsmac_mm_geometry g = { .sector_size = 512, .cluster_size = cluster, .record_size = record };

	return ntfsmac_mm_records(&g);
}

static bool fits(uint32_t sector, uint64_t sectors, uint64_t size)
{
	ntfsmac_mm_geometry g = { .sector_size = sector, .total_sectors = sectors };

	return ntfsmac_mm_fits(&g, size);
}

int main(void)
{
	CHECK(records(512, 1024) == 4);
	CHECK(records(4096, 1024) == 4);
	CHECK(records(8192, 1024) == 8);
	CHECK(records(16384, 1024) == 16);
	CHECK(records(65536, 1024) == 16);
	CHECK(records(2097152, 512) == 16);
	CHECK(records(4096, 4096) == 4);
	CHECK(records(65536, 4096) == 16);

	CHECK(fits(512, 100, 51200));
	CHECK(fits(512, 100, 51201));
	CHECK(!fits(512, 100, 51199));
	CHECK(!fits(512, 1, 0));
	CHECK(fits(4096, UINT64_MAX / 4096, UINT64_MAX));
	CHECK(!fits(4096, UINT64_MAX / 4096 + 1, UINT64_MAX)); /* the product is 0 in 64 bits */
	CHECK(!fits(512, UINT64_C(0x7fffffffffffffff), UINT64_MAX));
	if (failures == 0)
		puts("mm_geometry: ok");
	return failures ? 1 : 0;
}

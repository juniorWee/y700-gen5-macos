// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test: scripts/run-host-tests.sh more_memory. baldur-more-memory's ranges: the arithmetic, the check against the owners, the loader's table.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "baldur_more_memory.h"
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

typedef struct baldur_range R;
static const uint64_t kWindow = 0x8c0000000ull, kWindowEnd = 0xbfee00000ull;

static struct baldur_more_run judge(R r, const struct baldur_owner *now, size_t owners, const R *listed, size_t count)
{
	return baldur_run_judge(r, baldur_more_owners, BALDUR_MORE_OWNERS, now, owners, listed, count);
}

static void ranges(void)
{
	const R a = { 0x1000, 0x3000 };
	CHECK(baldur_range_whole(a) && baldur_range_pages(a) == 2);
	CHECK(!baldur_range_whole((R){ 0x1000, 0x1000 }) && !baldur_range_whole((R){ 0x3000, 0x1000 }) && !baldur_range_whole((R){ 0x1000, 0x2800 }) &&
	    !baldur_range_whole((R){ 0x1800, 0x3000 }));
	CHECK(baldur_range_pages((R){ 0x3000, 0x1000 }) == 0 && baldur_range_mib((R){ 0x3000, 0x1000 }) == 0);
	CHECK(!baldur_range_overlaps(a, (R){ 0, 0x1000 }) && !baldur_range_overlaps(a, (R){ 0x3000, 0x4000 }));         /* neighbours */
	CHECK(baldur_range_overlaps(a, (R){ 0, 0x1001 }) && baldur_range_overlaps(a, (R){ 0x2fff, 0x4000 }));           /* one byte */
	CHECK(baldur_range_overlaps(a, (R){ 0x1800, 0x1801 }) && baldur_range_overlaps(a, (R){ 0, ~0ull }) && baldur_range_overlaps(a, a));
	CHECK(!baldur_range_overlaps(a, (R){ 0x2000, 0x2000 }) && !baldur_range_overlaps((R){ 0x3000, 0x1000 }, a));    /* empty ones */
}

static void covered(void)
{
	const R r = { 0x10000, 0x20000 };
	CHECK(!baldur_range_covered(r, NULL, 0));
	CHECK(baldur_range_covered(r, (R[]){ { 0x10000, 0x20000 } }, 1) && baldur_range_covered(r, (R[]){ { 0, ~0ull } }, 1));
	CHECK(!baldur_range_covered(r, (R[]){ { 0x11000, 0x20000 } }, 1) && !baldur_range_covered(r, (R[]){ { 0x10000, 0x1f000 } }, 1));
	CHECK(baldur_range_covered(r, (R[]){ { 0x1c000, 0x30000 }, { 0x14000, 0x1c000 }, { 0x8000, 0x14000 } }, 3));    /* touching, the last first */
	CHECK(baldur_range_covered(r, (R[]){ { 0x8000, 0x18000 }, { 0x12000, 0x16000 }, { 0x17000, 0x21000 } }, 3));    /* overlapping */
	CHECK(!baldur_range_covered(r, (R[]){ { 0x8000, 0x18000 }, { 0x18001, 0x21000 } }, 2));                         /* a byte is missing */
	CHECK(!baldur_range_covered((R){ 0x20000, 0x10000 }, (R[]){ { 0, ~0ull } }, 1));
	CHECK(!baldur_range_covered(r, (R[]){ { 0x20000, 0x10000 }, { 0, 0 } }, 2));                                    /* broken entries */
}

static void tablet(void)
{
	const R high = baldur_more_runs[0], low = baldur_more_runs[1], all[] = { { 0x880000000ull, 0x8af6fd000ull }, { 0x8b0000000ull, 0x8b8500000ull } };
	const struct baldur_owner now[] = { { { kWindow, kWindowEnd }, "macOS already" } };

	CHECK(BALDUR_MORE_RUNS == 2 && baldur_range_mib(high) == 759 && baldur_range_mib(low) == 133);
	CHECK(baldur_range_pages(high) + baldur_range_pages(low) == 194301 + 34048);
	/* the first run is somebody else's in part, whatever the firmware's map says; the second is nobody's */
	struct baldur_more_run run = judge(high, now, 1, all, 2);
	CHECK(run.state == BALDUR_RUN_OWNED && run.owner.range.base == 0x880000000ull && strstr(run.owner.name, "lcp_dare"));
	run = judge(low, now, 1, all, 2);
	CHECK(run.state == BALDUR_RUN_FREE && run.owner.name == NULL && run.range.base == low.base && run.range.end == low.end);
	/* what is left of the first run behind that owner would be free */
	CHECK(judge((R){ 0x886000000ull, high.end }, now, 1, all, 2).state == BALDUR_RUN_FREE);
	/* a page more on any side is not */
	CHECK(judge((R){ low.base - 4096, low.end }, now, 1, all, 2).state == BALDUR_RUN_OWNED);
	CHECK(judge((R){ low.base, low.end + 4096 }, now, 1, all, 2).state == BALDUR_RUN_OWNED);
	CHECK(judge((R){ kWindow - 4096, kWindow + 4096 }, now, 1, all, 2).state == BALDUR_RUN_OWNED);
	CHECK(judge((R){ kWindow, kWindow + 4096 }, now, 1, all, 2).state == BALDUR_RUN_OWNED);
	/* the RAM disk inside the run: the loader's table may call it free all the same */
	const struct baldur_owner disk[] = { now[0], { { low.base + 0x4000000, low.base + 0x4001000 }, "the RAM disk" } };
	run = judge(low, disk, 2, all, 2);
	CHECK(run.state == BALDUR_RUN_OWNED && !strcmp(run.owner.name, "the RAM disk"));
	/* no table, an empty one, a hole of one page in it, a run that ends earlier (other tablets of this chip) */
	CHECK(judge(low, now, 1, NULL, 0).state == BALDUR_RUN_NO_TABLE);
	CHECK(judge(low, now, 1, all, 0).state == BALDUR_RUN_NOT_LISTED);
	CHECK(judge(low, now, 1, (R[]){ { low.base, 0x8b5500000ull }, { 0x8b5501000ull, low.end } }, 2).state == BALDUR_RUN_NOT_LISTED);
	CHECK(judge(low, now, 1, (R[]){ { low.base, 0x8b6400000ull } }, 1).state == BALDUR_RUN_NOT_LISTED);
	CHECK(judge((R){ low.base, low.base + 100 }, now, 1, all, 2).state == BALDUR_RUN_BROKEN);
	/* the owners below 4 GB and the gaps are whole ranges and touch the runs without a page between them */
	for (size_t i = 0; i < BALDUR_MORE_OWNERS; i++) {
		CHECK(baldur_range_whole(baldur_more_owners[i].range) && baldur_more_owners[i].name);
		CHECK(!baldur_range_overlaps(baldur_more_owners[i].range, low));
	}
	CHECK(baldur_more_owners[2].range.base == high.end && baldur_more_owners[2].range.end == low.base);
	CHECK(baldur_more_owners[3].range.base == low.end && baldur_more_owners[3].range.end == kWindow);
}

static void word(void)
{
	static const struct { uint32_t word; bool high, low; } want[] = { { 0, false, false }, { 1, false, false }, { 2, false, true }, { 3, true, true },
	    { 4, false, false }, { ~0u, false, false } };
	for (size_t i = 0; i < sizeof want / sizeof want[0]; i++) {
		CHECK(baldur_run_wanted(want[i].word, 0) == want[i].high && baldur_run_wanted(want[i].word, 1) == want[i].low);
		CHECK(!baldur_run_wanted(want[i].word, 2));
	}
}

int main(void)
{
	ranges();
	covered();
	tablet();
	word();
	printf("all passed\n");
	return 0;
}

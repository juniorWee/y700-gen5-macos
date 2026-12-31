// SPDX-License-Identifier: BSD-2-Clause-Patent
// What the times of the pictures say (/dev/baldurpace: package/BaldurGopDisplay/PanelPace.cpp). Plain C: tests/pace_stats.c.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {uint64_t us; uint32_t waited, apart;} PacePicture;
enum {PaceMost = 8192, PaceKinds = 7};
typedef struct {PacePicture at[PaceMost]; uint32_t count; uint64_t lost;} PaceList;

// Gaps up to these many microseconds, and longer ones. At 165 Hz: every refresh, every second one, every third one ...
static const uint32_t kPaceLimit[PaceKinds - 1] = {8333, 13000, 19000, 25000, 50000, 100000};
enum {PaceApart = 150000};                  // a longer gap is not a late picture but the end of a movement

typedef struct {
    uint32_t pictures, moving;              // moving: microseconds from the first to the last picture, without the pauses
    uint32_t first;                         // microseconds to the first one
    uint32_t longest, late120, late60, kinds[PaceKinds], pauses, apart;
    uint64_t waited;                        // the sum
} PaceSum;

// text: whole lines, as they were read.
static inline void pace_parse(PaceList *list, char *text)
{
    for (char *line = strtok(text, "\n"); line; line = strtok(NULL, "\n")) {
        unsigned long long us = 0;
        unsigned waited = 0, apart = 0;
        if (sscanf(line, "lost %llu", &us) == 1) list->lost += us;
        else if (sscanf(line, "%llu %u %u", &us, &waited, &apart) == 3 && list->count < PaceMost) list->at[list->count++] = (PacePicture){us, waited, apart};
    }
}

// The pictures from one time to another.
static inline PaceSum pace_sum(const PaceList *list, uint64_t from, uint64_t to)
{
    PaceSum s = {0};
    uint64_t before = 0;
    for (uint32_t i = 0; i < list->count; ++i) {
        const PacePicture p = list->at[i];
        if (p.us < from || p.us >= to) continue;
        ++s.pictures, s.waited += p.waited, s.apart += p.apart != 0;
        if (!before) s.first = (uint32_t)(p.us - from);
        else if (p.us - before > PaceApart) ++s.pauses;
        else {
            const uint32_t gap = (uint32_t)(p.us - before);
            uint32_t kind = 0;
            while (kind < PaceKinds - 1 && gap > kPaceLimit[kind]) ++kind;
            ++s.kinds[kind], s.moving += gap;
            s.late120 += gap > 8333, s.late60 += gap > 16667;
            if (gap > s.longest) s.longest = gap;
        }
        before = p.us;
    }
    return s;
}

// The twelve longest gaps of at least `least` microseconds inside a movement, in order of time; of equal ones the earlier. Returns how many there are in all.
typedef struct { uint64_t at; uint32_t us; } PaceGap;
static inline unsigned pace_top_gaps(const PaceList *list, uint64_t from, uint64_t to, uint32_t least, PaceGap kept[12])
{
    uint64_t before = 0;
    unsigned all = 0, n = 0;
    for (uint32_t i = 0; i < list->count; ++i) {
        const uint64_t us = list->at[i].us;
        if (us < from || us >= to) continue;
        if (before && us - before >= least && us - before <= PaceApart) {
            const PaceGap gap = {before, (uint32_t)(us - before)};
            ++all;
            if (n < 12) kept[n++] = gap;
            else {
                unsigned k = 0;
                for (unsigned o = 1; o < 12; ++o)
                    if (kept[o].us <= kept[k].us) k = o;         // the shortest, of equal ones the last
                if (gap.us > kept[k].us) {
                    for (; k < 11; ++k) kept[k] = kept[k + 1];
                    kept[11] = gap;
                }
            }
        }
        before = us;
    }
    return all;
}
// Those gaps, each with the time it begins after `from`: at the start, or in the middle?
static inline void pace_gaps(const PaceList *list, uint64_t from, uint64_t to, uint32_t least)
{
    PaceGap kept[12];
    const unsigned all = pace_top_gaps(list, from, to, least, kept);
    for (unsigned i = 0; i < all && i < 12; ++i)
        printf("%s%.0f ms at %.0f", i ? ", " : "    gaps: ", (double)kept[i].us / 1000, (double)(kept[i].at - from) / 1000);
    if (all > 12) printf(" (the longest of %u)", all);
    if (all) printf("\n");
}

// The pauses longer than that between two pictures, which count as the end of a movement and are in no gap above: right for a drag, but where something
// opens slowly they are what one sees. Returns how long they are together, in microseconds.
static inline uint64_t pace_pauses(const PaceList *list, uint64_t from, uint64_t to)
{
    uint64_t before = 0, all = 0;
    unsigned shown = 0;
    for (uint32_t i = 0; i < list->count; ++i) {
        const uint64_t us = list->at[i].us;
        if (us < from || us >= to) continue;
        if (before && us - before > PaceApart) {
            all += us - before;
            if (shown < 8) printf("%s%.0f ms at %.0f", shown++ ? ", " : "    no picture for ", (double)(us - before) / 1000, (double)(before - from) / 1000);
        }
        before = us;
    }
    if (shown) printf("\n");
    return all;
}

// Every picture later than 1/60 s, as pace_sum counts them, in microseconds of the kernel's clock: where the movement begins and ends, then for each when it came
// (after the beginning) and how long after the one before. Told without one too. With the times in the kernel's log ("BALDUR Heat") it can be asked what else
// happened then. Returns how many.
static inline unsigned pace_late(const PaceList *list, uint64_t from, uint64_t to)
{
    uint64_t before = 0;
    unsigned all = 0;
    printf("    late, us: %llu to %llu:", (unsigned long long)from, (unsigned long long)to);
    for (uint32_t i = 0; i < list->count; ++i) {
        const uint64_t us = list->at[i].us;
        if (us < from || us >= to) continue;
        if (before && us - before > 16667 && us - before <= PaceApart) ++all, printf(" %llu+%llu", (unsigned long long)(us - from), (unsigned long long)(us - before));
        before = us;
    }
    printf("\n");
    return all;
}

// Every picture there was, in microseconds after `from`, which is told by the kernel's clock: to lay other records beside it (baldur-watch, the film).
static inline unsigned pace_times(const PaceList *list, uint64_t from, uint64_t to)
{
    unsigned n = 0;
    printf("    pictures, us: %llu to %llu:", (unsigned long long)from, (unsigned long long)to);
    for (uint32_t i = 0; i < list->count; ++i)
        if (list->at[i].us >= from && list->at[i].us < to) ++n, printf(" %llu", (unsigned long long)(list->at[i].us - from));
    printf("\n");
    return n;
}

// Where the longest gap inside a movement begins; 0 without one. *length: its microseconds.
static inline uint64_t pace_longest(const PaceList *list, uint64_t from, uint64_t to, uint32_t *length)
{
    uint64_t before = 0, begins = 0;
    *length = 0;
    for (uint32_t i = 0; i < list->count; ++i) {
        const uint64_t us = list->at[i].us;
        if (us < from || us >= to) continue;
        if (before && us - before <= PaceApart && us - before > *length) *length = (uint32_t)(us - before), begins = before;
        before = us;
    }
    return begins;
}

static inline void pace_add(PaceSum *to, PaceSum s)
{
    to->pictures += s.pictures, to->moving += s.moving, to->first += s.first, to->late120 += s.late120, to->late60 += s.late60;
    to->pauses += s.pauses, to->apart += s.apart, to->waited += s.waited;
    for (int i = 0; i < PaceKinds; ++i) to->kinds[i] += s.kinds[i];
    if (s.longest > to->longest) to->longest = s.longest;
}

static inline void pace_print(const char *what, PaceSum s)
{
    if (!s.pictures) {
        printf("%-22s no picture\n", what);
        return;
    }
    printf("%-22s %4u pictures in %4u ms, the first after %3u ms; longest gap %5.1f ms; later than 1/120 s: %3u, than 1/60 s: %2u; swap to panel %.1f ms%s\n", what,
           s.pictures, s.moving / 1000, s.first / 1000, s.longest / 1000.0, s.late120, s.late60, (double)s.waited / s.pictures / 1000, s.apart ? "; apart" : "");
}

static inline void pace_total(const char *what, PaceSum s, uint32_t times)
{
    uint32_t gaps = 0;
    for (int i = 0; i < PaceKinds; ++i) gaps += s.kinds[i];
    if (!times || !gaps) return;
    printf("%s: %u times, %u pictures, %.1f a second while it moves; later than 1/120 s: %u of %u (%.1f %%), than 1/60 s: %u; longest %.1f ms; the first after %u ms\n",
           what, times, s.pictures, gaps * 1e6 / s.moving, s.late120, gaps, 100.0 * s.late120 / gaps, s.late60, s.longest / 1000.0, s.first / times / 1000);
    printf("%s: gaps in ms: up to 8.3: %u, 13: %u, 19: %u, 25: %u, 50: %u, 100: %u, more: %u\n", what, s.kinds[0], s.kinds[1], s.kinds[2], s.kinds[3], s.kinds[4], s.kinds[5],
           s.kinds[6]);
}

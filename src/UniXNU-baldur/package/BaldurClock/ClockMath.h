/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Wall time from the tablet's seconds counter: arithmetic only, so that tests/clock_host.c can run it.
 *
 * The PMK8850 counter counts whole seconds from the last time the PMIC lost its state. Android never writes it and keeps the
 * difference to wall time instead: wall time (ms) = counter * 1000 + offset. The offset is NOT a constant of the tablet: every
 * restart forced with the keys sets the counter back to 0 (15 new offsets in two days of testing), and Android learns a new offset
 * at its next start. A restart by software ("adb reboot bootloader") keeps the counter.
 *
 * An offset that is out of date is therefore always too small, never too large, and the time it gives is a lower bound of the true
 * time. So is "the moment the offset was learned plus the counter" when the counter stands behind where it stood then. With several
 * samples the largest result is the best one, and the calendar never has to be set back. */
#ifndef BALDUR_CLOCK_MATH_H
#define BALDUR_CLOCK_MATH_H
#include <stdint.h>

struct baldur_clock_sample {
    int64_t offset_ms;              /* wall time in ms since 1970 = counter * 1000 + offset_ms */
    int64_t learned_ms;             /* wall time at which it was learned, 0 when unknown */
};
enum baldur_clock_state {
    BALDUR_CLOCK_UNUSABLE = 0,      /* no believable time */
    BALDUR_CLOCK_FITS = 1,          /* the counter is past the point where the offset was learned */
    BALDUR_CLOCK_RESTARTED = 2      /* the counter started again since: *utc_ms is the earliest possible time */
};
static const int64_t kBaldurClockEarliestMs = 1796083200000ll;     /* 2026-12-01 00:00:00 UTC, before the first macOS start here */
static const int64_t kBaldurClockLatestMs = 4102444800000ll;       /* 2100-01-01 00:00:00 UTC */

static inline int baldur_clock_believable(int64_t utc_ms)
{
    return utc_ms >= kBaldurClockEarliestMs && utc_ms < kBaldurClockLatestMs;
}
static inline enum baldur_clock_state baldur_clock_evaluate(const struct baldur_clock_sample *s, uint32_t counter, int64_t *utc_ms)
{
    const int64_t counted = (int64_t)counter * 1000, slack = 5000;
    if (s->offset_ms <= 0 || s->offset_ms >= kBaldurClockLatestMs) return BALDUR_CLOCK_UNUSABLE;
    int64_t now = counted + s->offset_ms;
    enum baldur_clock_state state = BALDUR_CLOCK_FITS;
    if (baldur_clock_believable(s->learned_ms) && now + slack < s->learned_ms) {
        now = s->learned_ms + counted;
        state = BALDUR_CLOCK_RESTARTED;
    }
    if (!baldur_clock_believable(now)) return BALDUR_CLOCK_UNUSABLE;
    *utc_ms = now;
    return state;
}
#endif

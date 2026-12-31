// SPDX-License-Identifier: BSD-2-Clause-Patent
// A mouse's movement handed on evenly (BaldurPointer.cpp). A mouse of 125 reports a second gives a 60 Hz monitor two or three reports a refresh and the
// tablet's 165 Hz panel one or none, and a wireless one brings them 4 to 20 ms apart besides (docs/baldur-mouse.md): the pointer, and a window it drags,
// goes in uneven steps. Here the reports are played out on an even clock, a little later than they came: each gets its place on that clock, `slack` ms and one
// interval after it was due, the clock follows the mouse's own mean pace, and between two places the movement runs in a straight line. Every 2 ms or so the whole
// counts that have come due by then are handed on, not parts of them: macOS cuts the size of a movement down to whole counts before it looks up how much to
// accelerate it. A report's movement then arrives in `parts()` pieces, and the device says so (HIDPointerAccelerationMultiplier), so that the pointer is
// as fast as before. Only a movement of less than two and a half counts a report goes in parts of a count: that slow there is no acceleration yet, and a whole
// count of it would be taken for one of four a report (three quarters too far in round 232). What must not wait goes at once, in as many pieces: everything when switched off, and what is left when a button changes, so
// that a click lands where the hand put it. The sum of what is handed on is the sum of what came. A mouse that sends 400 reports a second or more goes through
// at once, until it brings larger movements far apart again. No kernel calls in here: tests/pointer_smooth.cpp runs it on a Mac.
#pragma once
#include <stdint.h>

namespace baldur_pointer {

enum : uint32_t {kTickUs = 2000, kUsualUs = 8000, kFastUs = 2500, kSlowestUs = 16000, kPauseUs = 40000, kLearn = 24, kWaiting = 8, kMostMs = 12, kDefaultMs = 3};

constexpr int64_t kOne = 256;            // a count, in what is handed on

// Whether n pieces of a movement of x,y counts are so small (under 5/8 of a count each) that they stay parts of a count.
inline bool slow(int64_t x, int64_t y, int64_t n) { return x < 100 && x > -100 && y < 100 && y > -100 && 64 * (x * x + y * y) < 25 * n * n; }
// The k-th of n pieces of d (in 1/256 count): whole counts spread evenly, with what d has beyond them in the last one; or, `parts`, simply n equal ones.
inline int64_t piece(int64_t d, unsigned k, unsigned n, bool parts)
{
    const int64_t unit = parts ? 1 : kOne, w = d / unit;
    return (w * int64_t(k + 1) / int64_t(n) - w * int64_t(k) / int64_t(n)) * unit + (k + 1 == n ? d % unit : 0);
}

class Smooth {                          // zeroed memory, then init(). One caller at a time (the device's gate, BaldurPointer.cpp)
public:
    void init(uint32_t intervalUs = kUsualUs)       // what the device says of itself
    {
        for (int a = 0; a < 2; ++a) came[a] = from[a] = gone[a] = 0;
        waiting = seen = 0, fast = false, apart = 0, last = since = place = 0;
        interval = pace = intervalUs < kFastUs ? uint32_t(kFastUs) : intervalUs > kSlowestUs ? uint32_t(kSlowestUs) : intervalUs;
        share = (interval + kTickUs / 2) / kTickUs;
    }
    bool resting() const { return waiting || came[0] * kOne != gone[0] || came[1] * kOne != gone[1]; }
    uint32_t intervalUs() const { return interval; }
    unsigned parts() const { return share; }
    uint32_t stepUs() const { const uint32_t us = interval / share; return us < 1000 ? 1000 : us; }      // between two ticks: `parts()` to a report, whatever the mouse's pace

    // A report of dx,dy counts at `now` (us). true: x,y (1/256 count) are to be handed on at once, in `pieces` pieces.
    bool report(uint64_t now, int32_t dx, int32_t dy, bool button, uint32_t slackMs, int64_t &x, int64_t &y, unsigned &pieces)
    {
        pieces = share * (waiting ? waiting + 1 : 1);
        came[0] += dx, came[1] += dy;
        const bool moved = dx || dy;
        if (moved) follow(now, slackMs * 1000, dx > 3 || dx < -3 || dy > 3 || dy < -3);
        if (!button && slackMs && !fast) {
            if (moved) put();
            return false;
        }
        all(x, y);
        return true;
    }

    // Every tick while resting(): what is due now, in 1/256 count. false: nothing.
    bool tick(uint64_t now, uint32_t slackMs, int64_t &x, int64_t &y)
    {
        if (!resting()) return false;
        if (!slackMs) { all(x, y); return true; }
        while (waiting && queue[0].at <= now) {
            since = queue[0].at, from[0] = queue[0].to[0], from[1] = queue[0].to[1];
            for (unsigned i = 1; i < waiting; ++i) queue[i - 1] = queue[i];
            --waiting;
        }
        int64_t due[2] = {from[0] * kOne, from[1] * kOne};
        if (waiting) {
            const uint64_t end = queue[0].at, longest = interval * 11ull / 5, begin = since + longest > end ? since : end - longest;
            if (now > begin)
            {
                const int64_t whole = int64_t(end - begin), d[2] = {queue[0].to[0] - from[0], queue[0].to[1] - from[1]};
                const int64_t unit = slow(d[0], d[1], (whole + stepUs() / 2) / stepUs()) ? 1 : kOne;
                for (int a = 0; a < 2; ++a) {
                    const int64_t n = 2 * d[a] * (kOne / unit) * int64_t(now - begin) + whole;
                    due[a] += (n >= 0 ? n / (2 * whole) : -((-n + 2 * whole - 1) / (2 * whole))) * unit;        // to the nearest one
                }
            }
        }
        x = due[0] - gone[0], y = due[1] - gone[1];
        gone[0] = due[0], gone[1] = due[1];
        return x || y;
    }

private:
    struct Place {uint64_t at; int64_t to[2];};

    // The place of a report that came now: `place`, one interval after the last one's (two or more when it is so late that the mouse must have left some out:
    // two that come together after a gap are two intervals, not three), pulled towards where it should be.
    void follow(uint64_t now, uint32_t slack, bool large)
    {
        const uint64_t gap = last && now > last ? now - last : 0;
        const bool first = !last || gap >= kPauseUs;
        last = now;
        if (first) {
            place = now + slack + interval;
            if (!waiting) since = now;                  // from rest: from now on, not from a step before
        } else {
            const int32_t g = int32_t(gap);
            pace = uint32_t(int32_t(pace) + (g - int32_t(pace)) / 8);
            if (fast) {                                 // moved slowly it says little, but never more than three counts at once
                apart = g > 5000 && large ? apart + 1 : 0;
                if (apart >= 16) fast = false, seen = 0, pace = interval = within(g);
            }
            if (seen < kLearn) {
                ++seen;
                interval = within(int32_t(interval) + (g - int32_t(interval)) / int32_t(seen < 7 ? seen + 1 : 8));
                place += interval;
                place = uint64_t(int64_t(place) + (int64_t(now + slack + interval) - int64_t(place)) / 4);
            } else {
                if (pace <= kFastUs + 8) fast = true;    // the mean stops up to 7 us above
                unsigned k = 1;
                place += interval;
                int64_t off = int64_t(now + slack + interval) - int64_t(place);
                for (; k < 5 && off * 4 > int64_t(interval) * 3; ++k) place += interval, off -= interval;
                place = uint64_t(int64_t(place) + off * 2 / 25);
                if (k == 1) interval = within(int32_t(interval) + int32_t(off / 250));
                if (pace * 8 < interval * 5 || pace * 8 > interval * 13) seen = 0;       // another pace than was learned
            }
        }
        const uint64_t soonest = now + 1000, after = (waiting ? queue[waiting - 1].at : since) + 500;
        if (place < soonest) place = soonest;
        if (place < after) place = after;
    }
    static uint32_t within(int32_t us) { return us < int32_t(kFastUs) ? uint32_t(kFastUs) : us > int32_t(kSlowestUs) ? uint32_t(kSlowestUs) : uint32_t(us); }
    void put()
    {
        if (waiting < kWaiting) ++waiting;              // full: the last two go as one
        queue[waiting - 1] = {place, {came[0], came[1]}};
    }
    void all(int64_t &x, int64_t &y)
    {
        x = came[0] * kOne - gone[0], y = came[1] * kOne - gone[1];
        for (int a = 0; a < 2; ++a) from[a] = came[a], gone[a] = came[a] * kOne;
        since = last, waiting = 0;
    }
    int64_t came[2], from[2], gone[2];                  // counts: all that came, those at the last place; what was handed on, in 1/256
    Place queue[kWaiting];
    uint64_t last, since, place;
    uint32_t interval, pace;                            // us: the clock's step; the mean of the last reports
    unsigned share, waiting, seen, apart;
    bool fast;
};

}  // namespace baldur_pointer

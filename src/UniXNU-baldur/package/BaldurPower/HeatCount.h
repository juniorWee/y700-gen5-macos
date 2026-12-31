// SPDX-License-Identifier: BSD-2-Clause-Patent
// How often the temperature takes a cluster down to level 1, when, and for how long (BaldurCpuFreq.cpp, from 104 C). It only counts: the rule is asked nothing
// and told nothing. No call into the kernel but snprintf; tests/heat_count.cpp runs the rule's own lines from BaldurCpuFreq.cpp against it.
// "Allowed" is what the temperature rule decides at its look every 250 ms, "given" what the cluster was last asked to take, by the work and not above that.
// Whether and when the cluster itself follows is not known, and a peak between two looks is not seen.
#pragma once
#include <stdint.h>

namespace baldur_heat {

constexpr int kStep = 1000, kDrop = 1040;                // 0.1 C: three levels a look; level 1 at once
constexpr int kNothingRead = -400;                       // below it: no reading (the driver says -1000)
constexpr unsigned kKept = 128, kALine = 5;              // drops kept for a report (a minute has room for 120), and told in one line
constexpr uint64_t kPause = 2000;                        // ms between two looks: the tablet slept or the thread stood still; nothing is known of that time

// The level that would be allowed if no temperature of the chip counted: the rest of the rule in BaldurCpuFreq.cpp.
constexpr uint32_t without(uint32_t ceiling, uint32_t warm, uint32_t low, uint32_t saving, bool rest)
{
    uint32_t l = ceiling;
    if (l > warm && l > low) l = warm > low ? warm : low;
    if (l > saving) l = saving;                          // Low Power Mode; the top level without it
    return rest && l > low ? low : l;
}

struct Look {
    uint64_t ms;                                         // the kernel's clock, as in its log and in /dev/baldurpace; it stands still while the tablet sleeps
    int temperature;                                     // 0.1 C
    uint32_t given;                                      // until this look
    uint32_t allowed, other;                             // from this look on, and what it would be without the chip's temperature
    uint32_t top;
};
struct Drop {
    uint64_t ms;
    int temperature, peak;                               // at the drop, and the highest until it was over
    uint32_t allowed, given;                             // before it; given 1: the clock did not change, the work had it there already
    uint32_t goal;                                       // it is over when so much is allowed again, or all that battery, Low Power Mode and the panel allow by then
    uint32_t lowMs, backMs;                              // how long level 1; how long until it was over, or until the next drop (cut)
    bool cut;
};
enum Holder : unsigned {Work, Heat, Others, Top, Holders};   // the work asks for less than is allowed; the chip's temperature; battery, Low Power Mode or the dark panel; nothing

class Count {
    Look last{};
    int temperature = 0;                                 // the last one that was read
    bool looked = false, known = false, open = false, low = false;
    Drop now{};
    void close(uint64_t ms, bool cut)
    {
        now.backMs = uint32_t(ms - now.ms), now.cut = cut;
        if (low) now.lowMs = now.backMs;
        open = low = false;
        if (over < kKept) list[over] = now;
        ++over;                                          // more than there is room for: counted all the same
    }
    static int put(char *to, unsigned long size, int length)   // what snprintf wrote, not what it would have written
    {
        return length < 0 || !size ? 0 : (unsigned long)length < size ? length : int(size - 1);
    }

public:
    // Since the last report. A drop is listed in the report after its end; drops: those that began.
    uint32_t drops = 0, steps = 0, over = 0;             // steps: how often 100 C was reached from below
    uint32_t lowMs = 0, backMs = 0, stepMs = 0;          // at level 1 by heat; from a drop until it was over; at 100 C or more but below 104
    uint32_t held[Holders] = {}, blindMs = 0;            // blindMs: without a reading, or between two looks too far apart; in no other number but a drop's own
    int peak = 0;
    Drop list[kKept] = {};

    void look(const Look &l)
    {
        const bool read = l.temperature > kNothingRead;
        if (known && l.ms - last.ms > kPause) {
            if (open) close(last.ms, true);
            blindMs += uint32_t(l.ms - last.ms), known = false;
        }
        if (known) {                                     // the time since the last look goes by what that look had decided
            const uint32_t passed = uint32_t(l.ms - last.ms);
            if (last.temperature <= kNothingRead) blindMs += passed;
            else {
                held[l.given < last.allowed ? Work : last.allowed < last.other ? Heat : last.other < last.top ? Others : Top] += passed;
                if (last.temperature >= kStep && last.temperature < kDrop) stepMs += passed;
            }
            if (low) lowMs += passed;
            if (open) backMs += passed;
        }
        const uint32_t before = looked ? last.allowed : l.given;   // also after a pause: the rule went on from there
        if (l.temperature >= kStep && temperature < kStep) ++steps;
        if (read) temperature = l.temperature;
        if (l.temperature > peak) peak = l.temperature;
        if (l.temperature >= kDrop && before > 1) {      // several looks in a row, or again before the level has risen at all, are one drop
            uint32_t goal = before;
            if (open) {
                if (now.goal > goal) goal = now.goal;    // a drop on the way back: the way is as long as it was
                close(l.ms, true);
            }
            now = {l.ms, l.temperature, l.temperature, before, l.given, goal, 0, 0, false};
            open = low = true;
            ++drops;
        } else if (open) {
            if (l.temperature > now.peak) now.peak = l.temperature;
            if (low && l.allowed > 1) low = false, now.lowMs = uint32_t(l.ms - now.ms);
            if (!low && l.allowed >= (now.goal < l.other ? now.goal : l.other)) close(l.ms, false);
        }
        last = l;
        looked = known = true;
    }
    // Everything told: a drop that is not over stays open and is listed next time.
    void told()
    {
        drops = steps = over = 0;
        lowMs = backMs = stepMs = blindMs = 0;
        for (uint32_t &h : held) h = 0;
        peak = 0;
    }

    // One cluster's sums; open since 0: no drop is open. The numbers' order is what work/drivers/resize-lab/tools/read_drops.py reads.
    int sums(char *to, unsigned long size, unsigned cluster, unsigned report) const
    {
        return put(to, size, snprintf(to, size, "BALDUR Heat: report %u to %llu ms, cluster %u: %u drops to level 1, %u ms there, %u ms until back; 100 C %u times, %u ms; "
                                                 "highest %d.%d C; held by the work %u, heat %u, battery or saving %u, nothing %u, not known %u ms; %u over, open since %llu ms\n", report,
                                       (unsigned long long)last.ms, cluster, drops, lowMs, backMs, steps, stepMs, peak / 10, peak % 10, held[Work], held[Heat], held[Others], held[Top],
                                       blindMs, over, open ? (unsigned long long)now.ms : 0ull));
    }
    // The drops from number `from` on, at most kALine: ms of the kernel's clock, allowed/given before, temperature then and the highest, ms at level 1, ms until
    // back (+: until the next drop or a pause).
    int listed(char *to, unsigned long size, unsigned cluster, unsigned report, unsigned from) const
    {
        const unsigned all = over < kKept ? over : kKept;
        if (from >= all) return 0;
        int n = put(to, size, snprintf(to, size, "BALDUR Heat: report %u, cluster %u drops:", report, cluster));
        for (unsigned i = from; i < all && i < from + kALine; ++i) {
            const Drop &d = list[i];
            n += put(to + n, size - unsigned(n), snprintf(to + n, size - unsigned(n), " %llu %u/%u %d.%d>%d.%d %u %u%s;", (unsigned long long)d.ms, d.allowed, d.given, d.temperature / 10,
                                                          d.temperature % 10, d.peak / 10, d.peak % 10, d.lowMs, d.backMs, d.cut ? "+" : ""));
        }
        return n + put(to + n, size - unsigned(n), snprintf(to + n, size - unsigned(n), "\n"));
    }
};

// Both clusters' counts and their report, which is taken at once and then told line by line: the governor has other things to do in between.
class Watch {
    Count counts[2], copy[2];
    unsigned number = 0, cluster = 2, from = 0;          // of the copy: the next line; cluster 2: all told
    bool sumsTold = false;

public:
    void look(unsigned d, const Look &l) { counts[d].look(l); }
    void take()                                          // a report that is not told yet is lost, and its number is missing in the log
    {
        for (unsigned d = 0; d < 2; ++d) copy[d] = counts[d], counts[d].told();
        ++number, cluster = from = 0, sumsTold = false;
    }
    bool next(char *to, unsigned long size)              // false: nothing to tell
    {
        for (; cluster < 2; ++cluster, from = 0, sumsTold = false) {
            if (!sumsTold) return sumsTold = true, copy[cluster].sums(to, size, cluster, number) > 0;
            if (copy[cluster].listed(to, size, cluster, number, from)) return from += kALine, true;
        }
        return false;
    }
    const Count &of(unsigned d) const { return counts[d]; }
    const Count &taken(unsigned d) const { return copy[d]; }
};

}  // namespace baldur_heat

// SPDX-License-Identifier: BSD-2-Clause-Patent
// Who is ahead of the desktop on the GPU's one ring? The driver writes a row for every finished job (native_adreno_tl, NativeAdrenoSubmit.cpp) once it
// has memory for them; here those rows become an answer for one job: how much of its waiting went to the desktop's own jobs, how much to other
// programs', and how much to nobody. Arithmetic only, no kernel calls: tests/gpu_queue.cpp.
#pragma once
#include <stdint.h>

namespace baldur_queue {

struct Job {
    uint32_t fence = 0;
    int32_t pid = 0;                                // 0: the display's own, the picture turned onto the panel
    uint32_t level = 0;                             // the clock when it was given, a row of the table
    bool again = false;                             // replayed after a recovery: its times say nothing
    bool desktop = false;                           // the display's or WindowServer's
    uint64_t given = 0, seen = 0;                   // the driver's clock, us: given to the ring; seen finished
    uint64_t from = 0, to = 0;                      // the GPU's clock in us; from is 0 without stamps
};

// A row as the driver writes it. The GPU's counter runs at 19.2 MHz.
inline Job parse(const volatile uint64_t *row)
{
    Job j;
    const uint64_t a = row[0], who = row[4], from = row[2], to = row[3];
    j.fence = uint32_t(a), j.pid = int32_t(who >> 32), j.level = uint32_t(who);
    j.given = row[1], j.seen = row[5], j.again = (row[6] >> 24 & 0xff) || row[7];
    if (a >> 58 == 31 && from && to >= from && to - from < 19200000ull * 60) j.from = from * 10 / 192, j.to = to * 10 / 192;
    return j;
}
inline bool before(uint32_t a, uint32_t b) { return int32_t(a - b) < 0; }

// Puts a job where its fence belongs: jobs are finished in nearly that order.
inline void insert(Job *all, uint32_t count, const Job &j)
{
    uint32_t at = count;
    for (; at && before(j.fence, all[at - 1].fence); --at) all[at] = all[at - 1];
    all[at] = j;
}

// What to add to the GPU's clock to get the driver's: no job starts before it is given (least), and none is seen finished before its end (most). Both clocks
// come from one crystal, so every job around narrows it: an idle GPU starts at once, and one of a thousand jobs is seen at once. Going outward from the
// job; a side ends where the counter began anew. Wider than kWide nothing is said: a processor that saw everything late must not be taken for a waiting GPU.
enum : int64_t {kWide = 1000};
struct Offset {int64_t least = 0, most = 0; bool known = false;};
inline Offset offset(const Job *all, uint32_t count, uint32_t at)
{
    Offset o;
    const auto take = [&](const Job &j) {
        if (!j.from || j.again) return true;
        const int64_t least = int64_t(j.given - j.from), most = int64_t(j.seen - j.to);
        const int64_t low = !o.known || least > o.least ? least : o.least, high = !o.known || most < o.most ? most : o.most;
        if (low > high + 50) return false;
        o.least = low, o.most = high, o.known = true;
        return true;
    };
    if (!all[at].from || all[at].again || !take(all[at])) return Offset{};
    for (uint32_t i = at; i && take(all[i - 1]); --i) {}
    for (uint32_t i = at + 1; i < count && take(all[i]); ++i) {}
    o.known = o.most - o.least <= kWide;
    return o;
}

enum : unsigned {kOthers = 4};
struct Other {int32_t pid = 0; uint32_t jobs = 0; uint64_t us = 0;};
struct Answer {
    bool known = false;
    uint64_t done = 0;                              // given until seen finished
    uint64_t waited = 0, ran = 0, late = 0;         // given until it began; began until its end; its end until that was seen
    uint64_t desktop = 0, others = 0, nobody = 0, unknown = 0;      // whose the waiting was, together `waited`
    uint64_t longest = 0, one = 0;                  // the longest piece of it that one job took; that one job of another program took
    Job ahead;                                      // the first of these
    Other other[kOthers];                           // the other programs, in the order met; the last, as process -1, together with all that found no place
};
inline uint64_t overlap(int64_t a, int64_t b, int64_t from, int64_t to)
{
    if (a < from) a = from;
    if (b > to) b = to;
    return b > a ? uint64_t(b - a) : 0;
}

// all: sorted by fence. The last stamp is taken when the command processor has read the job, and the drawing may go on. The next job's first stamp waits for
// that, so if the next one was surely in the ring by then, the job holds the GPU until then (or until it was seen finished). If the next one came later, nobody can
// tell drawing from a GPU that had gone to sleep: unknown.
inline Answer ask(const Job *all, uint32_t count, uint32_t at)
{
    Answer r;
    const Job &j = all[at];
    r.done = j.seen > j.given ? j.seen - j.given : 0;
    const Offset o = offset(all, count, at);
    if (!o.known) return r;
    const int64_t add = o.most, given = int64_t(j.given), begin = int64_t(j.from) + add, end = int64_t(j.to) + add, seen = int64_t(j.seen);
    r.known = true;
    r.ran = overlap(begin, end, given, seen), r.late = overlap(end, seen, given, seen);
    int64_t until = begin;                          // not yet given to anybody: [given, until)
    r.waited = overlap(given, begin, given, seen);
    for (uint32_t i = at; i && until > given;) {
        const Job &next = all[i], &p = all[--i];
        if (!p.from || p.again || p.fence + 1 != next.fence) break;             // no stamps, or a job is missing: the rest stays unknown
        const int64_t start = int64_t(p.from) + add, stop = int64_t(p.to) + add;
        if (start > until || stop > until + kWide) break;                       // the counter began anew
        int64_t over = until;                       // a fifth of a millisecond is no gap: the two clocks are not known better
        if (int64_t(p.seen) + 200 < until) over = int64_t(p.seen) > start ? int64_t(p.seen) : start;
        r.nobody += overlap(over, until, given, begin);
        const int64_t sure = int64_t(next.given) <= int64_t(p.to) + o.least || over <= stop + 200 ? over : stop;
        r.unknown += overlap(sure, over, given, begin);
        const uint64_t held = overlap(start, sure, given, begin);
        if (held) {
            if (p.desktop) r.desktop += held;
            else {
                r.others += held;
                unsigned k = 0;
                while (k + 1 < kOthers && r.other[k].jobs && r.other[k].pid != p.pid) ++k;
                if (!r.other[k].jobs) r.other[k].pid = p.pid;
                else if (r.other[k].pid != p.pid) r.other[k].pid = -1;
                ++r.other[k].jobs, r.other[k].us += held;
                if (held > r.one) r.one = held;
            }
            if (held > r.longest) r.longest = held, r.ahead = p;
        }
        until = start;
    }
    r.unknown += overlap(given, until, given, begin);
    return r;
}

// How long a job held the GPU, as above; between its stamps only when more cannot be said.
inline uint64_t held(const Job *all, uint32_t count, uint32_t at)
{
    const Job &j = all[at];
    if (!j.from || j.again) return 0;
    const uint64_t between = j.to - j.from;
    if (at + 1 >= count || all[at + 1].fence != j.fence + 1 || all[at + 1].from < j.to) return between;
    const Offset o = offset(all, count, at);
    if (!o.known || int64_t(all[at + 1].given) > int64_t(j.to) + o.least) return between;
    int64_t until = int64_t(j.seen) - o.most;
    if (int64_t(all[at + 1].from) < until) until = int64_t(all[at + 1].from);
    return until > int64_t(j.to) ? uint64_t(until) - j.from : between;
}

// The late ones of a span, added up: the turned pictures' and WindowServer's.
struct Sum {
    uint32_t jobs = 0, late = 0, unknown = 0;
    uint64_t waited = 0, desktop = 0, others = 0, nobody = 0, rest = 0, ran = 0, after = 0, most = 0;
    void add(const Answer &a, uint64_t limit)
    {
        ++jobs;
        if (a.done > most) most = a.done;
        if (a.done < limit) return;
        ++late;
        if (!a.known) return void(++unknown);
        waited += a.waited, desktop += a.desktop, others += a.others, nobody += a.nobody, rest += a.unknown, ran += a.ran, after += a.late;
    }
};

}  // namespace baldur_queue

// SPDX-License-Identifier: BSD-2-Clause-Patent
// xcrun clang++ -std=c++20 -O1 -fsanitize=address,undefined -Wall -Wextra package/adreno840/tests/gpu_queue.cpp -o /tmp/gpu_queue && /tmp/gpu_queue
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>
#include "../GpuQueue.h"
#define CHECK(x) do { if (!(x)) std::printf("FAILED line %d: %s\n", __LINE__, #x), std::exit(1); } while (0)
using namespace baldur_queue;

static constexpr uint64_t kClocks = 5000000000;     // the GPU's counter began that long before the driver's clock
static constexpr int32_t kServer = 180, kSafari = 800, kOther = 900;

// A job by the driver's clock: given, first stamp, last stamp, seen.
static Job job(uint32_t fence, int32_t pid, uint64_t given, uint64_t from, uint64_t to, uint64_t seen)
{
    Job j;
    j.fence = fence, j.pid = pid, j.desktop = !pid || pid == kServer, j.given = given, j.seen = seen, j.from = from + kClocks, j.to = to + kClocks;
    return j;
}
// A later job that starts and is seen at once: such ones tell how the two clocks lie.
static Job quick(uint32_t fence) { return job(fence, kServer, 900000, 900030, 901000, 901060); }
static bool near(uint64_t a, uint64_t b, uint64_t by = 160) { return a > b ? a - b <= by : b - a <= by; }
static bool whole(const Answer &a) { return near(a.waited, a.desktop + a.others + a.nobody + a.unknown, 1); }

int main()
{
    // The row as NativeAdrenoSubmit::release writes it.
    uint64_t row[8] = {uint64_t(77) | uint64_t(3) << 32 | uint64_t(31) << 58, 1000, 192, 1920, uint64_t(14) | uint64_t(kSafari) << 32, 3000, 0, 0};
    Job j = parse(row);
    CHECK(j.fence == 77 && j.pid == kSafari && j.level == 14 && j.given == 1000 && j.seen == 3000 && j.from == 10 && j.to == 100 && !j.again);
    row[0] = 77 | uint64_t(7) << 58;
    CHECK(!parse(row).from);                        // no stamps
    row[0] |= uint64_t(31) << 58, row[3] = 100;
    CHECK(!parse(row).from);                        // the end of another fence
    row[6] = 1 << 24;
    CHECK(parse(row).again);

    // Order, also across the end of the numbers.
    Job few[4];
    uint32_t n = 0;
    for (uint32_t f : {0xfffffffeu, 1u, 0xffffffffu, 0u}) insert(few, n++, job(f, 1, 0, 1, 2, 3));
    CHECK(few[0].fence == 0xfffffffe && few[1].fence == 0xffffffff && few[2].fence == 0 && few[3].fence == 1);

    // WindowServer's own picture takes 130 ms, the turn behind it 1 ms: nobody else is to blame.
    std::vector<Job> v = {job(10, kSafari, 1000, 1030, 2000, 2100), job(11, kServer, 5000, 5030, 135000, 135150), job(12, 0, 5100, 135050, 136050, 136100)};
    Answer a = ask(v.data(), 3, 2);
    CHECK(a.known && whole(a) && near(a.waited, 129950) && near(a.desktop, 129950) && !a.others && !a.unknown && near(a.ran, 1000) && near(a.done, 131000) && a.ahead.fence == 11);
    a = ask(v.data(), 3, 1);
    CHECK(whole(a) && a.waited < 100 && near(a.ran, 129970) && !a.others);
    CHECK(near(held(v.data(), 3, 1), 130020) && near(held(v.data(), 3, 0), 970));

    // A program's 90 ms job before it, another's two short ones, the drawing of the long one going on after its last stamp.
    v = {job(20, kSafari, 1000, 1030, 30000, 91100), job(21, kOther, 1100, 91000, 92000, 92100), job(22, kOther, 1200, 92050, 93000, 93100),
         job(23, kServer, 11000, 93050, 95000, 95100), job(24, 0, 11050, 95050, 96050, 96100)};
    a = ask(v.data(), 5, 4);
    CHECK(whole(a) && near(a.waited, 84000) && near(a.others, 82000) && near(a.desktop, 2000) && near(a.nobody, 0) && a.ahead.pid == kSafari && near(a.longest, 80000));
    CHECK(a.other[0].pid == kOther && a.other[0].jobs == 2 && a.other[1].pid == kSafari && a.other[1].jobs == 1 && !a.other[2].jobs);
    CHECK(near(held(v.data(), 5, 0), 89970));

    // Nothing was on the ring: the GPU took 40 ms to begin.
    v = {job(30, kServer, 1000, 1030, 2000, 2100), job(31, kServer, 9000, 49000, 50000, 50100), job(32, kServer, 60000, 60030, 61000, 61100)};
    a = ask(v.data(), 3, 1);
    CHECK(whole(a) && near(a.nobody, 40000) && !a.desktop && !a.others);

    // A job without stamps, one missing and one that ran again: what lies before is unknown, never somebody's.
    v = {job(40, kSafari, 1000, 1030, 50000, 50100), job(41, kSafari, 1000, 50050, 60000, 60100), job(42, 0, 2000, 60050, 61000, 61100), quick(43)};
    v[0].from = 0;
    a = ask(v.data(), 4, 2);
    CHECK(whole(a) && near(a.unknown, 48050) && near(a.others, 10000));
    v[0] = job(39, kSafari, 1000, 1030, 50000, 50100);
    a = ask(v.data(), 4, 2);
    CHECK(whole(a) && near(a.unknown, 48050));
    v[2].again = true;
    CHECK(!ask(v.data(), 4, 2).known && !held(v.data(), 4, 2));
    v[2].again = false, v[2].from = v[2].to = 0;
    CHECK(!ask(v.data(), 4, 2).known);

    // The GPU's counter began anew between two jobs: the waiting is nobody's, not the job's before.
    v = {job(50, kSafari, 1000, 1030, 30000, 30100), job(51, 0, 3000, 30050, 31000, 31060), quick(52)};
    v[1].from -= kClocks, v[1].to -= kClocks, v[2].from -= kClocks, v[2].to -= kClocks;
    a = ask(v.data(), 3, 1);
    CHECK(whole(a) && !a.others && near(a.unknown, 27050));

    // Five programs, four places: nothing is lost.
    v.clear();
    for (uint32_t i = 0; i < 6; ++i) v.push_back(job(60 + i, 1000 + int32_t(i), 100, 1000 + i * 1000, 1990 + i * 1000, 2050 + i * 1000));
    v.push_back(job(66, 0, 200, 7000, 8000, 8050)), v.push_back(quick(67));
    a = ask(v.data(), 8, 6);
    uint64_t us = 0;
    uint32_t jobs = 0;
    for (const Other &o : a.other) us += o.us, jobs += o.jobs;
    CHECK(whole(a) && us == a.others && jobs == 6 && a.other[2].pid == 1003 && a.other[3].pid == -1 && a.other[3].jobs == 3);

    Sum s;
    s.add(a, 100), s.add(a, 100000), s.add(Answer{}, 0);
    CHECK(s.jobs == 3 && s.late == 2 && s.unknown == 1 && s.others == a.others && s.most == a.done);

    // Made-up rings: the parts are the whole, and each program gets what it had, but for the time until a job is seen finished (under 0.1 ms each here).
    std::mt19937 random(7);
    for (int round = 0; round < 3000; ++round) {
        const uint32_t count = 40;
        std::vector<Job> all;
        uint64_t given = 1000, free = 0;
        for (uint32_t i = 0; i < count; ++i) {
            given += random() % 3000;
            const uint64_t from = (given + 20 > free ? given + 20 : free) + random() % 20, to = from + random() % 9000;
            const int32_t pid = std::vector<int32_t>{0, kServer, kSafari, kOther}[random() % 4];
            free = to + random() % 400;
            all.push_back(job(round * count + i - 500, pid, given, from, to, free + 20 + random() % 60));
        }
        const uint32_t at = 20 + random() % 20;
        uint64_t others = 0, desktop = 0;
        const uint64_t begin = all[at].from - kClocks;
        for (uint32_t i = 0; i < at; ++i) {
            const int64_t end = std::min(int64_t(all[i].seen), int64_t(all[i + 1].from - kClocks));
            const uint64_t h = overlap(int64_t(all[i].from - kClocks), end, int64_t(all[at].given), int64_t(begin));
            (!all[i].pid || all[i].pid == kServer ? desktop : others) += h;
        }
        const Answer r = ask(all.data(), count, at);
        CHECK(r.known && whole(r) && near(r.others, others, 400 + r.unknown) && near(r.desktop, desktop, 400 + r.unknown) && r.unknown <= 400 * 20);
    }
    // The processor sees two jobs 30 ms late and nothing else tells the clocks apart: no answer. The turn did not wait at all.
    v = {job(70, kSafari, 1000, 2000, 33000, 63000), job(71, 0, 33000, 33000, 34000, 64000)};
    CHECK(!ask(v.data(), 2, 1).known && near(held(v.data(), 2, 0), 31000));
    v.push_back(job(72, kServer, 70000, 70030, 71000, 71060));                  // one job more that is seen at once
    a = ask(v.data(), 3, 1);
    CHECK(a.known && a.waited < 200 && near(a.late, 30000));

    // The next job comes after the last stamp of the one before: drawing still, or a GPU that wakes up late? Unknown, not the program's.
    v = {job(80, kSafari, 1000, 1030, 2000, 43000), job(81, 0, 3000, 43000, 44000, 44060), job(82, 0, 50000, 50030, 51000, 51060)};
    a = ask(v.data(), 3, 1);
    CHECK(whole(a) && !a.others && near(a.unknown, 40000) && near(held(v.data(), 3, 0), 970));
    v[1].given = 2100;                              // a tenth of a millisecond after it: still nobody can tell
    a = ask(v.data(), 3, 1);
    CHECK(whole(a) && !a.others && near(held(v.data(), 3, 0), 970));
    v[1].given = 1900;                              // it was in the ring by then: the drawing it is
    a = ask(v.data(), 3, 1);
    CHECK(whole(a) && near(a.others, 41000) && a.one == a.others && near(held(v.data(), 3, 0), 41970));

    std::puts("gpu_queue: all right");
}

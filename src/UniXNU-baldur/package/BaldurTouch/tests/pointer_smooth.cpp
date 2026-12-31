// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of PointerSmooth.h: nothing lost, whole counts only, a button takes the rest along, a fast mouse goes through, the end of a movement, evenness on
// displays of 60 and 165 Hz, other paces than the device says, turns.
// xcrun clang++ -std=c++20 -O1 -Wall -Wextra -fsanitize=address,undefined tests/pointer_smooth.cpp -o /tmp/pointer_smooth && /tmp/pointer_smooth
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <vector>
#include "../MousePlay.h"
#include "../PointerSmooth.h"
using namespace baldur_pointer;
static int failed;
#define CHECK(ok) do { if (!(ok)) { printf("FAILED line %d: %s\n", __LINE__, #ok); ++failed; } } while (0)

struct Result {double sum, uneven60, uneven165, delayMs, tailMs, most; unsigned handed;};

static double uneven(const std::vector<double> &x, size_t until, size_t period)        // x every 100 us
{
    std::vector<double> steps;
    for (size_t k = 8000; k + period < until; k += period) steps.push_back(x[k + period] - x[k]);
    unsigned bad = 0, all = 0;
    for (size_t k = 1; k + 1 < steps.size(); ++k) {
        const double b = (steps[k - 1] + steps[k + 1]) / 2, r = b ? steps[k] / b : 1;
        ++all, bad += r < .75 || r > 1.33;
    }
    return all ? double(bad) / all : 0;
}
static Result play(const std::vector<uint64_t> &at, int counts, uint32_t slack, uint32_t says = kUsualUs)
{
    Smooth s;
    s.init(says);
    std::vector<double> places;
    double x = 0, area = 0, most = 0;
    size_t i = 0;
    uint64_t end = 0;
    unsigned handed = 0;
    uint64_t next = at.front();
    for (uint64_t t = at.front(); t < at.back() + 200000; t += 100) {
        int64_t mx = 0, my = 0;
        unsigned pieces = 0;
        while (i < at.size() && at[i] <= t)
            if (s.report(at[i++], counts, 0, false, slack, mx, my, pieces)) x += double(mx) / kOne, ++handed;
        if (t < next) { places.push_back(x); area += double(i) * counts - x; continue; }
        next += s.stepUs();
        if (s.tick(t, slack, mx, my)) { x += double(mx) / kOne, ++handed, end = t; if (t > at.front() + 500000) most = fmax(most, fabs(double(mx) / kOne)); CHECK(my == 0); }
        places.push_back(x);
        area += double(i) * counts - x;
    }
    const size_t until = (at.back() - at.front()) / 100 - 500;
    return {x, uneven(places, until, 167), uneven(places, until, 61), area * 0.1 / (double(at.size()) * counts), end > at.back() ? (end - at.back()) / 1000.0 : 0, most, handed};
}
static std::vector<uint64_t> every(unsigned us, unsigned n) { std::vector<uint64_t> v; for (unsigned i = 0; i < n; ++i) v.push_back(1000000 + uint64_t(i) * us); return v; }

int main()
{
    std::vector<uint64_t> wireless;
    uint64_t t = 1000000;
    for (unsigned i = 0; i < 1500; ++i) wireless.push_back(t), t += baldur_mouse::kWirelessGaps[i % baldur_mouse::kWirelessCount] * 10ull;
    for (int counts : {2, 10, 60, -10}) for (uint32_t slack : {3u, 6u}) {
        const Result off = play(wireless, counts, 0), on = play(wireless, counts, slack), e = play(every(8000, 1500), counts, slack);
        printf("%3d counts, slack %u: uneven at 60 Hz %4.1f -> %4.1f %%, at 165 Hz %4.1f -> %4.1f %%; an even mouse %4.1f and %4.1f %%; delay %.1f ms, the end %.0f ms after the last report, the most at once %.0f\n",
               counts, slack, off.uneven60 * 100, on.uneven60 * 100, off.uneven165 * 100, on.uneven165 * 100, e.uneven60 * 100, e.uneven165 * 100, on.delayMs, on.tailMs, on.most);
        CHECK(on.sum == 1500.0 * counts && off.sum == 1500.0 * counts && e.sum == 1500.0 * counts);
        CHECK(on.delayMs < 6 + slack && on.delayMs > 3 && on.tailMs < 30);
        CHECK(on.uneven60 < off.uneven60 * 0.6 && on.uneven165 < off.uneven165 * 0.4 && e.uneven60 < 0.03 && e.uneven165 < 0.2);
    }
    for (unsigned us : {4000u, 7000u, 10000u, 11250u, 15000u}) {            // the device says 8 ms and sends at another pace (Bluetooth)
        const Result r = play(every(us, 1500), 24, 3), as = play(every(us, 1500), 24, 0);
        printf("every %5u us though it says 8000: uneven at 60 Hz %4.1f -> %4.1f %%, at 165 Hz %4.1f -> %4.1f %%, delay %.1f ms\n", us, as.uneven60 * 100, r.uneven60 * 100, as.uneven165 * 100, r.uneven165 * 100, r.delayMs);
        CHECK(r.sum == 1500 * 24 && r.uneven60 <= as.uneven60 + 0.01 && r.uneven60 < 0.03 && r.delayMs < us / 2000.0 + 6);
    }
    const Result f = play(every(1000, 3000), 3, 3);
    CHECK(f.sum == 9000 && f.delayMs < 0.4);                                // through as it is, once its pace is known
    printf("1000 a second: delay %.2f ms, handed on %u times for 3000 reports\n", f.delayMs, f.handed);
    // Bluetooth: two reports together every 15 ms. Even at 60 Hz, and no delay that grows.
    std::vector<uint64_t> pairs;
    for (unsigned i = 0; i < 1500; ++i) pairs.push_back(1000000 + uint64_t(i / 2) * 15000 + (i & 1) * 300);
    const Result p = play(pairs, 12, 3), pas = play(pairs, 12, 0);
    printf("two together every 15 ms: uneven at 60 Hz %4.1f -> %4.1f %%, at 165 Hz %4.1f -> %4.1f %%, delay %.1f ms\n", pas.uneven60 * 100, p.uneven60 * 100, pas.uneven165 * 100, p.uneven165 * 100, p.delayMs);
    CHECK(p.sum == 1500 * 12 && p.uneven60 < 0.03 && p.delayMs < 12);
    // From rest: no jump. A tick right after the first report has at most a fifth of it.
    { Smooth r; r.init(); int64_t fx = 0, fy = 0; unsigned fn = 0; CHECK(!r.report(5000000, 100, 0, false, 3, fx, fy, fn)); (void)r.tick(5001900, 3, fx, fy); CHECK(fx <= 20 * kOne); }
    // Pieces: whole, all of it, no two differ by more than one.
    for (int d : {0, 1, -1, 3, 10, -10, 127, -32768, 65534}) for (unsigned n : {1u, 2u, 4u, 5u, 8u, 72u}) {
        for (bool parts : {false, true}) for (int64_t rest : {0, 77}) {
        const int64_t all = d * kOne + (d < 0 ? -rest : rest);
        int64_t sum = 0, low = piece(all, 0, n, parts), high = low;
        for (unsigned k = 0; k < n; ++k) { const int64_t p = piece(all, k, n, parts); if (!parts && k + 1 < n) CHECK(!(p % kOne)); sum += p; if (p < low) low = p; if (p > high) high = p; }
        CHECK(sum == all && high - low <= (parts ? 1 + int64_t(n) : kOne + rest));
        }
    }
    // A button takes the rest with it, at once; an empty report without a button holds nothing up.
    Smooth s;
    s.init();
    CHECK(s.parts() == 4);
    int64_t x = 0, y = 0;
    unsigned n = 0;
    CHECK(!s.report(1000, 20, -7, false, 3, x, y, n) && s.resting());
    CHECK(s.tick(5000, 3, x, y) && x > 0 && x < 20 * kOne && y < 0 && y > -7 * kOne && !(x % kOne) && !(y % kOne));
    const int64_t bx = x, by = y;
    CHECK(s.report(5500, 1, 0, true, 3, x, y, n) && x + bx == 21 * kOne && y + by == -7 * kOne && !s.resting() && n == 8);
    CHECK(!s.tick(7000, 3, x, y));
    CHECK(!s.report(13000, 0, 0, false, 3, x, y, n) && !s.resting());
    CHECK(s.report(13500, 0, 0, true, 3, x, y, n) && !x && !y && !s.resting());        // let go without a movement: the button still goes, now
    // Switched off in the middle: the rest goes with the next tick.
    CHECK(!s.report(20000, 50, 0, false, 3, x, y, n) && s.tick(22000, 0, x, y) && x == 50 * kOne && !s.resting());
    // Turns, pauses, bursts at one moment, the most a report can say: nothing lost, never past where the hand was.
    srand(7);
    int64_t came = 0, gone = 0, high = 0, low = 0;
    uint64_t now = 100000, tick = now;
    for (int i = 0; i < 200000; ++i) {
        const uint64_t next = now + (rand() % 50 ? rand() % 12000 : rand() % 200000);
        for (; tick < next; tick += kTickUs) if (s.tick(tick, 3, x, y)) { gone += x; CHECK(gone <= high * kOne && gone >= low * kOne); }
        if (!s.resting()) high = low = came;
        now = next;
        const int d = rand() % 100 ? rand() % 41 - 20 : rand() % 65535 - 32767;
        came += d; if (came > high) high = came; if (came < low) low = came;
        if (s.report(now, d, 0, !(rand() % 300), 3, x, y, n)) { gone += x; CHECK(gone == came * kOne); }
        if (failed > 5) break;
    }
    for (unsigned i = 0; i < 100 && s.resting(); ++i, tick += kTickUs) if (s.tick(tick, 3, x, y)) gone += x;
    CHECK(gone == came * kOne && !s.resting());
    // Two counts a report: no piece as large as a count, so that macOS does not take it for a faster movement. A fast mouse, then a slow one's larger steps.
    { Smooth r; r.init(); int64_t fx = 0, fy = 0; unsigned fn = 0; uint64_t at = 1000000, w = at;
      for (int i = 0; i < 200; ++i, at += 8000) { (void)r.report(at, 2, 0, false, 3, fx, fy, fn); for (; w < at + 8000; w += r.stepUs()) if (r.tick(w, 3, fx, fy)) CHECK(fx < kOne); }
      for (int i = 0; i < 200; ++i, at += 1000) (void)r.report(at, 2, 0, false, 3, fx, fy, fn);
      CHECK(r.report(at, 1, 0, false, 3, fx, fy, fn) && !r.resting());                                                     // through at once now
      for (int i = 0; i < 40; ++i, at += 12000) CHECK(r.report(at, 1, 0, false, 3, fx, fy, fn));                           // the same mouse, slowly
      for (int i = 0; i < 40; ++i, at += 8000) (void)r.report(at, 10, 0, false, 3, fx, fy, fn);
      CHECK(!r.report(at, 10, 0, false, 3, fx, fy, fn) && r.resting()); }
    puts(failed ? "FAILED" : "all passed");
    return failed != 0;
}

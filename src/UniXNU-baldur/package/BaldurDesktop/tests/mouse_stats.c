// SPDX-License-Identifier: BSD-2-Clause-Patent
// xcrun clang -O1 -Wall -Wextra -fsanitize=address,undefined package/BaldurDesktop/tests/mouse_stats.c -o /tmp/mouse_stats && /tmp/mouse_stats
// A drag made up: 125 even reports a second, the events 1.2 ms after each, the pointer there 2.5 ms after with a gain of 1.5, the window 9 ms after,
// a 60 Hz display; one report late by 3 ms, one lost on its way. The numbers the account gives must say exactly that.
#include "../mouse/MouseStats.h"
#define CHECK(ok) do { if (!(ok)) { printf("FAILED line %d: %s\n", __LINE__, #ok); ++failed; } } while (0)
static int failed;
static MouseData d;
static const uint64_t ms = 1000000ull;

int main(void)
{
    // The kernel's record, parsed from text as the device gives it.
    char text[200000];
    int n = snprintf(text, sizeof text, "lost 2\n0 %llu 0 0 0 1 1\n", 1000 * ms);        // the press at 1000 ms
    int32_t pos = 0, dir = 1;
    for (int i = 1; i <= 374; ++i) {                                                     // 3 s of sway: 2 counts a report, turning at 100
        pos += dir * 2;
        if (pos >= 100) dir = -1; else if (pos <= -100) dir = 1;
        n += snprintf(text + n, sizeof text - (size_t)n, "%d %llu %u %d 0 1 2\nrubbish\n", i, (1000 + 8 * i) * ms + (i == 50 ? 3 * ms : 0), i == 50 ? 3000000u : 0u, dir * 2);
    }
    n += snprintf(text + n, sizeof text - (size_t)n, "375 %llu 0 0 0 0 3\n", (1000 + 8 * 375) * ms);   // the release
    mouse_parse(&d, text);
    CHECK(d.nHanded == 376 && d.lost == 2 && d.handed[0].kind == MousePress && d.handed[375].kind == MouseRelease && d.handed[50].late == 3000000u && d.handed[1].dx == 2);
    uint64_t from = 0, to = 0;
    CHECK(mouse_span(&d, &from, &to) && from == 1000 * ms && to == 4000 * ms);
    // The events: 1.2 ms after each moving report, seen 0.3 ms after that; the 100th report's event never comes. Before the sway: a pointer at 500,300.
    double x = 500, w = 200;
    d.pointer[d.nPointer++] = (MousePlace){900 * ms, x, 300};
    d.window[d.nWindow++] = (MousePlace){900 * ms, w, 100};
    d.event[d.nEvent++] = (MouseEvent){1000 * ms + 1200000, 1000 * ms + 1500000, x, 300, 3};
    for (uint32_t i = 1; i < 375; ++i) {
        const MouseHanded *h = &d.handed[i];
        x += 1.5 * h->dx, w += 1.5 * h->dx;
        if (i != 100) d.event[d.nEvent++] = (MouseEvent){h->ns + 1200000, h->ns + 1500000, x, 300, 2};
        d.pointer[d.nPointer++] = (MousePlace){h->ns + 2500000, x, 300};
        d.window[d.nWindow++] = (MousePlace){h->ns + 9000000, w, 100};
    }
    d.event[d.nEvent++] = (MouseEvent){4000 * ms + 1200000, 4000 * ms + 1500000, x, 300, 4};
    // The refreshes: every 16.667 ms from 990 ms; at each the latest pointer and window places.
    for (uint64_t t = 990 * ms; t < 4100 * ms; t += 16666667ull) {
        double px = 500, wx = 200;
        for (uint32_t i = 0; i < d.nPointer && d.pointer[i].ns <= t; ++i) px = d.pointer[i].x;
        for (uint32_t i = 0; i < d.nWindow && d.window[i].ns <= t; ++i) wx = d.window[i].x;
        d.refresh[d.nRefresh++] = (MouseRefresh){t, px, 300, wx, 100};
    }
    static double v[MouseMost], cum[MouseMost];
    static uint64_t cumAt[MouseMost], t[MouseMost];
    double q[6];
    // Apart: 373 gaps of 8 ms but two around the late one: 11 and 5.
    int k = 0;
    for (uint32_t i = 0; i < d.nHanded; ++i) if (d.handed[i].kind == MouseSway) t[k++] = d.handed[i].ns;
    k = mouse_apart(t, (uint32_t)k, from, to, 200, v, MouseMost);
    mouse_quantiles(v, k, q);
    CHECK(k == 373 && fabs(q[2] - 8) < 1e-9 && fabs(q[5] - 11) < 1e-9 && fabs(v[0] - 5) < 1e-9);   // v is sorted by now: the one short gap first
    // The gain and the latencies.
    int nCum = 0;
    const double gain = mouse_gain(&d, from, to, cum, &nCum, cumAt);
    CHECK(fabs(gain - 1.5) < 1e-9 && nCum == 376);
    k = mouse_latency(d.pointer, d.nPointer, from, to, 500, gain, cum, cumAt, nCum, 150, v, MouseMost);
    mouse_quantiles(v, k, q);
    CHECK(k == 374 && fabs(q[0] - 2.5) < 1e-9 && fabs(q[5] - 2.5) < 1e-9);
    k = mouse_latency(d.window, d.nWindow, from, to, 200, gain, cum, cumAt, nCum, 150, v, MouseMost);
    mouse_quantiles(v, k, q);
    CHECK(k == 373 && fabs(q[2] - 9) < 1e-9 && fabs(q[5] - 9) < 1e-9);   // the last move comes 1 ms after the release: outside the sway
    int lost = 0;
    k = mouse_seen(&d, from, to, 8, v, MouseMost, &lost);
    mouse_quantiles(v, k, q);
    CHECK(k == 373 && lost == 1 && fabs(q[2] - 1.5) < 1e-9 && fabs(q[5] - 1.5) < 1e-9);
    // At the refreshes: 2 or 3 reports a refresh, so steps of 6 or 9 points and ratios 1.5 and 0.667; the window the same, 9 ms later; the pointer
    // never stands still inside the sway, except at the turns (2 reports of 0 net when turning: pos 98 -> 100 -> 98).
    static MouseSteps s;
    const int refreshes = mouse_steps(&d, from, to, &s);
    CHECK(refreshes >= 179 && refreshes <= 181);
    CHECK(s.pointerStill <= 4 && s.windowStill <= 4 && s.nPointerStep >= 175 && s.nWindowStep >= 175);
    mouse_quantiles(s.pointerStep, s.nPointerStep, q);
    CHECK(fabs(q[0] - 6) < 1e-6 && fabs(q[5] - 9) < 1e-6);               // 2 counts of 1.5 points, 2 or 3 reports a refresh
    mouse_quantiles(s.pointerRatio, s.nPointerRatio, q);
    CHECK(q[0] > 0.6 && q[0] < 0.7 && q[5] > 1.4 && q[5] < 1.6);
    // The account prints without tripping over anything.
    MouseSetup setup = {2, 2, 125, 2, 100, 3, 60, 2, 0, "yes"};
    mouse_report(stdout, &d, &setup);
    FILE *raw = fopen("/dev/null", "w");
    mouse_raw(raw, &d);
    fclose(raw);
    // Nothing recorded: the account says so and does not divide by nothing.
    static MouseData empty;
    mouse_report(stdout, &empty, &setup);
    CHECK(!mouse_span(&empty, &from, &to));
    printf("mouse stats: %s\n", failed ? "FAILED" : "all passed");
    return failed ? 1 : 0;
}

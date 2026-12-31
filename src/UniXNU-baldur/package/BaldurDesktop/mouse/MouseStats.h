// SPDX-License-Identifier: BSD-2-Clause-Patent
// What a drag by the pretended mouse (package/BaldurTouch/MousePlay.h) or by the pretended finger (/dev/baldurpace) says, from four records kept while
// it went: the kernel's hand-overs, the events macOS delivered, the pointer's place whenever it changed, the window's place whenever it moved, and
// at each refresh of the display both places. Plain C: tests/mouse_stats.c. Everything in nanoseconds of the uptime clock, places in points of the
// global coordinates (CoreGraphics: the main display's top left is 0,0).
#pragma once
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {uint64_t ns; uint32_t late, seq; int16_t dx, dy; uint8_t buttons, kind;} MouseHanded;   // a line of the kernel's record
typedef struct {uint64_t ns, seen; double x, y; uint8_t type;} MouseEvent;   // its own time, when this program got it, where; type 1 moved, 2 dragged, 3 down, 4 up
typedef struct {uint64_t ns; double x, y;} MousePlace;
typedef struct {uint64_t ns; double px, py, wx, wy;} MouseRefresh;
enum {MouseMost = 65536, MouseRefreshMost = 16384, MouseKinds = 5};
enum {MouseMove, MousePress, MouseSway, MouseRelease, MouseStop};

typedef struct {
    MouseHanded handed[MouseMost]; uint32_t nHanded; uint64_t lost;
    MouseEvent event[MouseMost]; uint32_t nEvent;
    MousePlace pointer[MouseMost]; uint32_t nPointer;
    MousePlace window[MouseMost]; uint32_t nWindow;
    MouseRefresh refresh[MouseRefreshMost]; uint32_t nRefresh;
} MouseData;

// text: whole lines of the kernel's record, as read. Lines that are not of its forms are skipped.
static inline void mouse_parse(MouseData *d, char *text)
{
    for (char *line = strtok(text, "\n"); line; line = strtok(NULL, "\n")) {
        unsigned long long ns = 0, lost = 0;
        unsigned seq = 0, late = 0, buttons = 0, kind = 0;
        int dx = 0, dy = 0;
        if (sscanf(line, "lost %llu", &lost) == 1) { d->lost += lost; continue; }
        if (sscanf(line, "%u %llu %u %d %d %u %u", &seq, &ns, &late, &dx, &dy, &buttons, &kind) != 7 || kind >= MouseKinds || d->nHanded >= MouseMost) continue;
        d->handed[d->nHanded++] = (MouseHanded){ns, late, seq, (int16_t)dx, (int16_t)dy, (uint8_t)buttons, (uint8_t)kind};
    }
}

static int mouse_compare(const void *a, const void *b) { const double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }

// 1 %, 10 %, the middle, 90 %, 99 % and the most of n values (sorted in place). n < 1: zeros.
static inline void mouse_quantiles(double *v, int n, double out[6])
{
    static const double at[6] = {.01, .1, .5, .9, .99, 1};
    for (int i = 0; i < 6; ++i) out[i] = 0;
    if (n < 1) return;
    qsort(v, (size_t)n, sizeof *v, mouse_compare);
    for (int i = 0; i < 6; ++i) out[i] = v[(int)((n - 1) * at[i] + 0.5)];
}

static inline void mouse_spread(FILE *f, const char *what, double *v, int n)
{
    double q[6];
    mouse_quantiles(v, n, q);
    if (n < 3) fprintf(f, "%s: %d\n", what, n);
    else fprintf(f, "%s: %d, 1%% %.2f  10%% %.2f  middle %.2f  90%% %.2f  99%% %.2f  most %.2f\n", what, n, q[0], q[1], q[2], q[3], q[4], q[5]);
}

// The sway: from the press to the release (the kernel's record), else from the first to the last event with the button down.
static inline bool mouse_span(const MouseData *d, uint64_t *from, uint64_t *to)
{
    *from = *to = 0;
    for (uint32_t i = 0; i < d->nHanded; ++i) {
        if (d->handed[i].kind == MousePress && !*from) *from = d->handed[i].ns;
        if (d->handed[i].kind == MouseRelease && *from) { *to = d->handed[i].ns; return true; }
    }
    if (*from) { *to = d->handed[d->nHanded - 1].ns; return true; }    // no release seen: up to the last report
    for (uint32_t i = 0; i < d->nEvent; ++i) {
        if (d->event[i].type == 3 && !*from) *from = d->event[i].ns;
        if (d->event[i].type == 4 && *from) { *to = d->event[i].ns; return true; }
    }
    if (*from && d->nEvent) { *to = d->event[d->nEvent - 1].ns; return true; }
    return false;
}

// Differences between consecutive times within [from, to], in ms; a gap over `most` ms is a pause, not counted. Returns the count.
static inline int mouse_apart(const uint64_t *t, uint32_t n, uint64_t from, uint64_t to, double most, double *out, int room)
{
    int k = 0;
    for (uint32_t i = 1; i < n && k < room; ++i) {
        if (t[i - 1] < from || t[i] > to || t[i] < t[i - 1]) continue;
        const double ms = (double)(t[i] - t[i - 1]) / 1e6;
        if (ms <= most) out[k++] = ms;
    }
    return k;
}

// The gain: how many points the pointer moves for a count (acceleration): the pointer's travel over the sway against the counts' travel.
// The counts' position after each sway report (cum[i], the sum so far) is what the matching below uses; returns the gain, 0 when nothing moved.
static inline double mouse_gain(const MouseData *d, uint64_t from, uint64_t to, double *cum, int *nCum, uint64_t *cumAt)
{
    int32_t pos = 0, least = 0, most = 0;
    *nCum = 0;
    for (uint32_t i = 0; i < d->nHanded && *nCum < MouseMost; ++i) {
        if (d->handed[i].ns < from || d->handed[i].ns > to) continue;
        if (d->handed[i].kind == MouseSway) pos += d->handed[i].dx;
        cum[*nCum] = pos, cumAt[*nCum] = d->handed[i].ns, ++*nCum;
        if (pos > most) most = pos;
        if (pos < least) least = pos;
    }
    double pLeast = 1e300, pMost = -1e300;
    for (uint32_t i = 0; i < d->nPointer; ++i) {
        if (d->pointer[i].ns < from || d->pointer[i].ns > to) continue;
        if (d->pointer[i].x < pLeast) pLeast = d->pointer[i].x;
        if (d->pointer[i].x > pMost) pMost = d->pointer[i].x;
    }
    if (most == least || pMost <= pLeast) return 0;
    return (pMost - pLeast) / (double)(most - least);
}

// For each place seen at a time during the sway: how long after the hand-over of the report that put it there. The report: the one of the last
// `within` ms whose counts' position, times the gain, is nearest the place's travel from x0. Returns the count; the latencies in ms.
static inline int mouse_latency(const MousePlace *p, uint32_t n, uint64_t from, uint64_t to, double x0, double gain, const double *cum, const uint64_t *cumAt,
                                int nCum, double within, double *out, int room)
{
    int k = 0, j = 0;
    if (gain <= 0 || nCum < 1) return 0;
    for (uint32_t i = 0; i < n && k < room; ++i) {
        if (p[i].ns < from || p[i].ns > to) continue;
        const double travel = (p[i].x - x0) / gain;
        while (j < nCum && cumAt[j] <= p[i].ns) ++j;        // j: the first report after this place
        int best = -1;
        double bestOff = 1e300;
        for (int m = j - 1; m >= 0 && (double)(p[i].ns - cumAt[m]) / 1e6 <= within; --m) {
            const double off = fabs(cum[m] - travel);
            if (off < bestOff) bestOff = off, best = m;
        }
        if (best < 0) continue;
        out[k++] = (double)(p[i].ns - cumAt[best]) / 1e6;
    }
    return k;
}

// The events against the hand-overs: for each sway report the event nearest in time within half an interval; how long after it this program saw
// the event (ms); `lost` counts the reports without one. Returns the count.
static inline int mouse_seen(const MouseData *d, uint64_t from, uint64_t to, double intervalMs, double *out, int room, int *lost)
{
    int k = 0;
    uint32_t j = 0;
    *lost = 0;
    for (uint32_t i = 0; i < d->nHanded && k < room; ++i) {
        const MouseHanded *h = &d->handed[i];
        if (h->ns < from || h->ns > to || h->kind != MouseSway || (h->dx == 0 && h->dy == 0)) continue;   // an empty report makes no event
        while (j < d->nEvent && d->event[j].ns + (uint64_t)(intervalMs * 5e5) < h->ns) ++j;
        int best = -1;
        double bestOff = intervalMs / 2;
        for (uint32_t m = j; m < d->nEvent; ++m) {
            const double off = fabs(((double)d->event[m].ns - (double)h->ns) / 1e6);
            if ((double)d->event[m].ns > (double)h->ns + intervalMs * 5e5) break;   // past half an interval after it
            if (off < bestOff && (d->event[m].type == 1 || d->event[m].type == 2)) bestOff = off, best = (int)m;
        }
        if (best < 0) { ++*lost; continue; }
        out[k++] = ((double)d->event[best].seen - (double)h->ns) / 1e6;
    }
    return k;
}

// At the refreshes within the sway: the pointer's and the window's step from the one before; how many refreshes had none, and each step against the
// one before it (when both moved by more than half a point). Returns the number of refreshes looked at.
typedef struct {int refreshes, pointerStill, windowStill, nPointerRatio, nWindowRatio, nPointerStep, nWindowStep; double pointerRatio[MouseRefreshMost], windowRatio[MouseRefreshMost], pointerStep[MouseRefreshMost], windowStep[MouseRefreshMost];} MouseSteps;

static inline int mouse_steps(const MouseData *d, uint64_t from, uint64_t to, MouseSteps *s)
{
    memset(s, 0, sizeof *s);
    double lastP = 0, lastW = 0;
    bool have = false;
    for (uint32_t i = 0; i < d->nRefresh; ++i) {
        const MouseRefresh *r = &d->refresh[i];
        if (r->ns < from || r->ns > to) { have = false; continue; }
        if (!have) { have = true; lastP = lastW = 0; s->refreshes++; continue; }
        ++s->refreshes;
        const double p = fabs(r->px - d->refresh[i - 1].px), w = fabs(r->wx - d->refresh[i - 1].wx);
        if (p < .5) ++s->pointerStill; else { s->pointerStep[s->nPointerStep++] = p; if (lastP > .5) s->pointerRatio[s->nPointerRatio++] = p / lastP; }
        if (w < .5) ++s->windowStill; else { s->windowStep[s->nWindowStep++] = w; if (lastW > .5) s->windowRatio[s->nWindowRatio++] = w / lastW; }
        lastP = p, lastW = w;
    }
    return s->refreshes;
}

typedef struct {unsigned screen, screens, rate; double step, amplitude, seconds, refreshHz, scale; int finger; const char *placed;} MouseSetup;

// The whole account, numbers only.
static inline void mouse_report(FILE *f, MouseData *d, const MouseSetup *setup)
{
    static double v[MouseMost], cum[MouseMost];
    static uint64_t t[MouseMost], cumAt[MouseMost];
    static MouseSteps steps;
    uint64_t from = 0, to = 0;
    const bool span = mouse_span(d, &from, &to);
    const double intervalMs = setup->rate ? 1000.0 / setup->rate : 0;
    fprintf(f, "screen %u of %u at %.0fx, refresh %.2f a second; %s, step %.3f points a report, amplitude %.0f points, %.1f s; placed: %s\n", setup->screen, setup->screens,
            setup->scale, setup->refreshHz, setup->finger ? "a finger" : "a mouse", setup->step, setup->amplitude, setup->seconds, setup->placed);
    if (setup->rate) fprintf(f, "mouse: %u reports a second asked for: one every %.3f ms, %.2f a refresh\n", setup->rate, intervalMs, setup->refreshHz > 0 ? setup->rate / setup->refreshHz : 0);
    if (!span) { fprintf(f, "no press and release: nothing was measured\n"); return; }
    fprintf(f, "the sway: %.3f s from the press to the release\n", (double)(to - from) / 1e9);
    // The kernel's record.
    if (d->nHanded) {
        int kinds[MouseKinds] = {0}, n = 0, empty = 0;
        for (uint32_t i = 0; i < d->nHanded; ++i) {
            if (d->handed[i].ns < from || d->handed[i].ns > to) continue;
            ++kinds[d->handed[i].kind];
            if (d->handed[i].kind == MouseSway) { t[n++] = d->handed[i].ns; if (!d->handed[i].dx && !d->handed[i].dy) ++empty; }
        }
        fprintf(f, "kernel: %d reports in the sway (%d press, %d sway of which %d empty, %d release), %llu lines lost\n", kinds[1] + kinds[2] + kinds[3], kinds[1], kinds[2], empty, kinds[3], (unsigned long long)d->lost);
        int k = mouse_apart(t, (uint32_t)n, from, to, 200, v, MouseMost);
        mouse_spread(f, "kernel: handed over, ms apart", v, k);
        k = 0;
        for (uint32_t i = 0; i < d->nHanded; ++i) if (d->handed[i].ns >= from && d->handed[i].ns <= to) v[k++] = d->handed[i].late / 1000.0;
        mouse_spread(f, "kernel: handed over after it was due, us", v, k);
    }
    // The events.
    {
        int n = 0, k;
        for (uint32_t i = 0; i < d->nEvent; ++i) if (d->event[i].ns >= from && d->event[i].ns <= to && (d->event[i].type == 1 || d->event[i].type == 2)) t[n++] = d->event[i].ns;
        k = mouse_apart(t, (uint32_t)n, from, to, 200, v, MouseMost);
        mouse_spread(f, "events: their own times, ms apart", v, k);
        k = 0;
        for (uint32_t i = 0; i < d->nEvent; ++i) if (d->event[i].ns >= from && d->event[i].ns <= to && d->event[i].seen >= d->event[i].ns) v[k++] = (double)(d->event[i].seen - d->event[i].ns) / 1e6;
        mouse_spread(f, "events: seen after their own time, ms", v, k);
        if (d->nHanded && intervalMs > 0) {
            int lost = 0;
            k = mouse_seen(d, from, to, intervalMs, v, MouseMost, &lost);
            fprintf(f, "events: %d of the kernel's moving reports have one within half an interval, %d have none\n", k, lost);
            mouse_spread(f, "events: seen after the hand-over, ms", v, k);
        }
    }
    // The pointer and the window.
    {
        int nCum = 0, k;
        const double gain = d->nHanded ? mouse_gain(d, from, to, cum, &nCum, cumAt) : 0;
        int n = 0;
        for (uint32_t i = 0; i < d->nPointer; ++i) if (d->pointer[i].ns >= from && d->pointer[i].ns <= to) t[n++] = d->pointer[i].ns;
        k = mouse_apart(t, (uint32_t)n, from, to, 200, v, MouseMost);
        fprintf(f, "pointer: %d changes of place in the sway\n", n);
        mouse_spread(f, "pointer: changed, ms apart", v, k);
        n = 0;
        for (uint32_t i = 0; i < d->nWindow; ++i) if (d->window[i].ns >= from && d->window[i].ns <= to) t[n++] = d->window[i].ns;
        k = mouse_apart(t, (uint32_t)n, from, to, 200, v, MouseMost);
        fprintf(f, "window: %d moves in the sway\n", n);
        mouse_spread(f, "window: moved, ms apart", v, k);
        if (gain > 0) {
            double x0 = 0, w0 = 0;
            bool haveX = false, haveW = false;
            for (uint32_t i = 0; i < d->nPointer; ++i) if (d->pointer[i].ns <= from) x0 = d->pointer[i].x, haveX = true;
            for (uint32_t i = 0; i < d->nWindow; ++i) if (d->window[i].ns <= from) w0 = d->window[i].x, haveW = true;
            if (!haveX && d->nPointer) x0 = d->pointer[0].x, haveX = true;
            if (!haveW && d->nWindow) w0 = d->window[0].x, haveW = true;
            fprintf(f, "gain: %.3f points a count (the pointer's travel against the counts')\n", gain);
            if (haveX) { k = mouse_latency(d->pointer, d->nPointer, from, to, x0, gain, cum, cumAt, nCum, 150, v, MouseMost); mouse_spread(f, "pointer: there after the hand-over, ms", v, k); }
            if (haveW) { k = mouse_latency(d->window, d->nWindow, from, to, w0, gain, cum, cumAt, nCum, 150, v, MouseMost); mouse_spread(f, "window: moved after the hand-over, ms", v, k); }
        }
    }
    // At the refreshes.
    if (mouse_steps(d, from, to, &steps) > 2) {
        fprintf(f, "refreshes: %d in the sway, the pointer without a step at %d, the window at %d\n", steps.refreshes, steps.pointerStill, steps.windowStill);
        mouse_spread(f, "refreshes: the pointer's step, points", steps.pointerStep, steps.nPointerStep);
        mouse_spread(f, "refreshes: the pointer's step against the one before", steps.pointerRatio, steps.nPointerRatio);
        mouse_spread(f, "refreshes: the window's step, points", steps.windowStep, steps.nWindowStep);
        mouse_spread(f, "refreshes: the window's step against the one before", steps.windowRatio, steps.nWindowRatio);
    } else fprintf(f, "refreshes: none recorded in the sway\n");
}

// The raw records, for a later look: one line each, k the kernel's, e an event, p the pointer, w the window, r a refresh.
static inline void mouse_raw(FILE *f, const MouseData *d)
{
    for (uint32_t i = 0; i < d->nHanded; ++i) fprintf(f, "k %u %llu %u %d %d %u %u\n", d->handed[i].seq, (unsigned long long)d->handed[i].ns, d->handed[i].late, d->handed[i].dx, d->handed[i].dy, d->handed[i].buttons, d->handed[i].kind);
    for (uint32_t i = 0; i < d->nEvent; ++i) fprintf(f, "e %llu %llu %.2f %.2f %u\n", (unsigned long long)d->event[i].ns, (unsigned long long)d->event[i].seen, d->event[i].x, d->event[i].y, d->event[i].type);
    for (uint32_t i = 0; i < d->nPointer; ++i) fprintf(f, "p %llu %.2f %.2f\n", (unsigned long long)d->pointer[i].ns, d->pointer[i].x, d->pointer[i].y);
    for (uint32_t i = 0; i < d->nWindow; ++i) fprintf(f, "w %llu %.2f %.2f\n", (unsigned long long)d->window[i].ns, d->window[i].x, d->window[i].y);
    for (uint32_t i = 0; i < d->nRefresh; ++i) fprintf(f, "r %llu %.2f %.2f %.2f %.2f\n", (unsigned long long)d->refresh[i].ns, d->refresh[i].px, d->refresh[i].py, d->refresh[i].wx, d->refresh[i].wy);
}

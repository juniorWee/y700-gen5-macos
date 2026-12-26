// SPDX-License-Identifier: BSD-2-Clause-Patent
// baldur-workbench: what the checks calculate, without any framework, for the tool and its host test (tests/work_math.c).
#pragma once
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---- the long kernels ---------------------------------------------------------------------------------------------------------------------
// A step is x -> a x + c in 32 bits. A GPU has to do them one after the other, because a and c come from a buffer; the processors get the result of
// any number of steps with a few multiplications. So the work of eight seconds can be checked exactly, thread by thread, in a moment.

typedef struct { uint32_t a, c; } WorkStep;

static inline WorkStep work_then(WorkStep first, WorkStep second)
{
    return (WorkStep){second.a * first.a, second.a * first.c + second.c};
}
static inline WorkStep work_steps(WorkStep one, uint64_t count)
{
    WorkStep all = {1, 0};
    for (; count; count >>= 1, one = work_then(one, one))
        if (count & 1) all = work_then(all, one);
    return all;
}
static inline uint32_t work_apply(WorkStep s, uint32_t x) { return s.a * x + s.c; }

// Where thread id starts, eight numbers each.
static inline uint32_t work_start(uint32_t id, uint32_t lane) { return (id * 8u + lane + 1u) * 2654435761u ^ 0x5bd1e995u; }

typedef struct { uint32_t threads, wrong, untouched; } WorkLong;    // untouched: still as they were at the start

static inline WorkLong work_check_long(const uint32_t *state, uint32_t threads, WorkStep one, uint64_t count)
{
    const WorkStep all = work_steps(one, count);
    WorkLong r = {threads, 0, 0};
    for (uint32_t id = 0; id < threads; ++id) {
        bool right = true, same = true;
        for (uint32_t lane = 0; lane < 8; ++lane) {
            const uint32_t from = work_start(id, lane), is = state[id * 8u + lane];
            right &= is == work_apply(all, from);
            same &= is == from;
        }
        r.wrong += !right;
        r.untouched += !right && same;
    }
    return r;
}

// ---- pictures -----------------------------------------------------------------------------------------------------------------------------

typedef struct { uint32_t most; uint64_t over, values; } WorkBytes;

// Two pictures of bytes: the largest difference, and how many values differ by more than allowed.
static inline WorkBytes work_compare_bytes(const uint8_t *a, const uint8_t *b, size_t count, uint32_t allowed)
{
    WorkBytes r = {0, 0, count};
    for (size_t at = 0; at < count;) {
        const size_t end = count - at < 4096 ? count : at + 4096;
        uint8_t most = 0;
        for (size_t i = at; i < end; ++i) {
            const uint8_t d = a[i] > b[i] ? (uint8_t)(a[i] - b[i]) : (uint8_t)(b[i] - a[i]);
            most = d > most ? d : most;
        }
        if (most > r.most) r.most = most;
        if (most > allowed)
            for (size_t i = at; i < end; ++i) r.over += (uint32_t)abs(a[i] - b[i]) > allowed;
        at = end;
    }
    return r;
}

typedef struct { double most; uint64_t over, values; } WorkFloats;

// The same with numbers; one that is no number counts as wrong and as infinitely far off.
static inline WorkFloats work_compare_floats(const float *a, const float *b, size_t count, double allowed)
{
    WorkFloats r = {0, 0, count};
    for (size_t i = 0; i < count; ++i) {
        const double d = fabs((double)a[i] - (double)b[i]);
        if (!(d <= allowed)) ++r.over;
        if (!(d <= r.most)) r.most = isnan(d) ? INFINITY : d;
    }
    return r;
}

static inline uint64_t work_hash(uint64_t hash, const void *bytes, size_t count)      // hash: 0 at the start
{
    const uint8_t *at = (const uint8_t *)bytes;
    if (!hash) hash = 0xcbf29ce484222325ull;
    for (; count >= 8; count -= 8, at += 8) {
        uint64_t word;
        memcpy(&word, at, 8);
        hash = (hash ^ word) * 0x100000001b3ull;
        hash ^= hash >> 29;
    }
    for (; count; --count) hash = (hash ^ *at++) * 0x100000001b3ull;
    return hash;
}

static inline double work_psnr(uint64_t squares, uint64_t values)      // decibels; two equal pictures: 99
{
    if (!values || !squares) return 99;
    const double db = 10 * log10(255.0 * 255.0 * (double)values / (double)squares);
    return db > 99 ? 99 : db;
}

// ---- the kernel's lines -------------------------------------------------------------------------------------------------------------------
// The GPU's clock and the temperatures of GPU and CPU are in the kernel's log only ("[iceland-gpu] live L18(1200MHz) ...", every 30 s while the GPU has
// work). lab.sh, which is root, puts the newest of them into a file; other messages can stand on the same line.

typedef struct {
    bool live, given_up;
    unsigned mhz, busy, cap, average, hangs;
    double gpu, cpu, battery;
} WorkKernel;

static inline WorkKernel work_kernel(const char *text)
{
    WorkKernel k = {0};
    const char *at = NULL;
    for (const char *next = text; (next = strstr(next, "live L")); ++next) at = next;      // the last one
    if (at && sscanf(at, "live L%*u(%uMHz) bw=%*u busy=%u%% cap=L%*u(%uMHz) g=%lfC c=%lfC b=%lfC, since the last line %u MHz", &k.mhz, &k.busy, &k.cap, &k.gpu, &k.cpu,
                     &k.battery, &k.average) == 7) k.live = true;
    for (const char *next = text; (next = strstr(next, "GpuRecover: hang #")); ++next) {
        const unsigned number = (unsigned)strtoul(next + 18, NULL, 10);
        if (number > k.hangs) k.hangs = number;
    }
    k.given_up = strstr(text, "the device is lost") != NULL;
    return k;
}

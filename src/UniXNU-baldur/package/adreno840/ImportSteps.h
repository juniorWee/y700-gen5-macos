// SPDX-License-Identifier: BSD-2-Clause-Patent
// Which part of an import takes the time: with baldur-gpu-calls=2 every call "import" and "map" leaves a record of its own times, and the parts inside it leave another.
// scripts/build-baldur-adreno840.py puts the readings of the clock into its copies of NativeAdrenoPublish.cpp, NativeAdrenoMemory.cpp and NativeAdrenoVm.cpp, ImportSteps.cpp keeps
// them, sysctl debug.baldur_import_steps hands out those of a span of time. Times, sizes and process numbers only: no address, no contents.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// t in mach_absolute_time, ran: how long the thread had run on a processor by then, in the same ticks.
// StepImport, StepMap: the call: 0 entered, 1 left, 2 no place but how long it waited for the driver's lock; an import also 3 before and 4 after the client's own books of it, under the lock.
// status: what it answered.
// StepPages, inside an import: 0 before the descriptor is made, 1 made, 2 pinned, 3 room for the list, 4 walked, 5 looked at. asks: how often the descriptor was asked for the next run.
// how: 1 had to be tried again for reading only, 2 no page is cached.
// StepTables, inside a map, under the lock: 0 room is there, 1 checked, 2 routes looked at, 3 a place for it found, 4 caches written back, 5 tables written, 6 entered in the lists. how: 1 an import,
// 2 for writing, 4 nothing else could share its pages, 8 the GPU sees the caches, 16 the caches were to be written back.
// pages of 4 KiB; runs: pieces of memory that follow each other.
enum {StepImport = 1, StepMap = 2, StepPages = 3, StepTables = 4, StepTimes = 7};
typedef struct {uint64_t t[StepTimes], ran[StepTimes], tid; int32_t pid; uint32_t seq, pages, runs, asks, status; uint8_t kind, how, none[6];} ImportStep;
_Static_assert(sizeof(ImportStep) == 152, "ImportStep");
enum {ImportStepsKept = 65536, ImportStepsEnough = 1024};

// To and from the record, which may be written over meanwhile: word by word, all but seq.
typedef uint32_t __attribute__((may_alias)) ImportStepWord;
static inline void import_step_copy(ImportStep *to, const ImportStep *from)
{
    for (unsigned i = 0; i < sizeof *to / 4; ++i)
        if (i != offsetof(ImportStep, seq) / 4) __atomic_store_n((ImportStepWord *)to + i, __atomic_load_n((const ImportStepWord *)from + i, __ATOMIC_RELAXED), __ATOMIC_RELAXED);
}
static inline uint64_t import_step_ended(const ImportStep *at) { return at->t[at->kind == StepPages ? 5 : at->kind == StepTables ? 6 : 1]; }

// Walks the record from the newest back. True: it belongs to the span. *old counts those that ended before it (GpuCalls.h, gpu_call_within).
static inline bool import_step_within(const ImportStep *at, uint64_t from, uint64_t to, uint32_t *old)
{
    if (import_step_ended(at) < from) return ++*old, false;
    *old = 0;
    return at->t[0] <= to;
}

// SPDX-License-Identifier: BSD-2-Clause-Patent
// When the pictures came: a ring of times, nothing else. No kernel in here: tests/panel_pace.cpp.
#pragma once
#include <stdint.h>

class OSObject;
typedef void (*baldur_turn_ended)(OSObject *display, const void *request, bool drawn);

// A picture has just been handed to the panel. swapped: when macOS handed it over (0: not known); apart: turned by a thread of its own.
extern "C" void baldur_pace_picture(uint64_t swapped, uint64_t shown, bool apart);
extern "C" uint32_t baldur_pace_count(void);    // pictures shown so far, always counted

namespace baldur_pace {

struct Picture {uint64_t us; uint32_t waited, apart;};              // since the machine's start; from the swap to here, 0: not known

// One writer (the thread that draws), one reader.
struct Ring {
    static constexpr uint32_t kSize = 4096;                         // 25 s at 165 Hz
    Picture at[kSize];
    uint64_t written, read;

    void add(const Picture &p)
    {
        const uint64_t n = __atomic_load_n(&written, __ATOMIC_RELAXED);
        at[n % kSize] = p;
        __atomic_store_n(&written, n + 1, __ATOMIC_RELEASE);
    }
    // The next one that has not been read; false: none. lost: how many were overwritten before that. Those about to be are not touched.
    bool next(Picture &p, uint64_t &lost)
    {
        lost = 0;
        for (;;) {
            const uint64_t n = __atomic_load_n(&written, __ATOMIC_ACQUIRE), oldest = n > kSize - 64 ? n - (kSize - 64) : 0;
            if (read < oldest) lost += oldest - read, read = oldest;
            if (read >= n) return false;
            p = at[read % kSize];
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            if (__atomic_load_n(&written, __ATOMIC_ACQUIRE) - read >= kSize) continue;      // written over meanwhile
            ++read;
            return true;
        }
    }
};

// "tap X Y MS" or "drag X Y X2 Y2 MS": a word and that many numbers, one line. False: not that.
inline bool command(const char *text, uint32_t length, const char *word, uint32_t *out, uint32_t numbers)
{
    uint32_t i = 0, n = 0;
    for (; word[i]; ++i) if (i >= length || text[i] != word[i]) return false;
    while (n < numbers) {
        if (i >= length || text[i] != ' ') return false;
        uint32_t digits = 0;
        uint64_t v = 0;
        for (++i; i < length && text[i] >= '0' && text[i] <= '9' && digits < 9; ++i, ++digits) v = v * 10 + uint32_t(text[i] - '0');
        if (!digits) return false;
        out[n++] = uint32_t(v);
    }
    return i == length || (i + 1 == length && text[i] == '\n');
}

}  // namespace baldur_pace

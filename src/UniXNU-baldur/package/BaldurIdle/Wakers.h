// SPDX-License-Identifier: BSD-2-Clause-Patent
// Who keeps the cores awake, counted by name: the threads that an interrupt makes run, and the functions that timers call. One table, filled from any core and any
// context (with a thread's lock held too): no lock, no memory, no waiting. A row is never given back.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace baldur_idle {

enum WakerKind : uint32_t { kThread = 0, kTimerCall = 1, kDriverTimer = 2 };        // as the kernel's patch 0140 says it

struct Waker {
    uint64_t key;           // 0: free
    uint32_t times, kind, ready;
    char name[120];
};

// What a waiting thread waits in: the return addresses on its stack, the innermost first. The stack lies from LOW to HIGH, FRAME is its last frame. The thread may run on
// meanwhile, then the frames are old ones: nothing outside of the stack is read, and it always ends.
inline unsigned places(uintptr_t low, uintptr_t high, uintptr_t frame, uintptr_t *pc, unsigned most)
{
    unsigned n = 0;
    while (n < most && frame >= low && frame < high && high - frame >= 2 * sizeof(uintptr_t) && !(frame & 15)) {
        const volatile uintptr_t *const at = reinterpret_cast<const volatile uintptr_t *>(frame);
        const uintptr_t next = at[0], back = at[1];
        if (!back) break;
        pc[n++] = back;
        if (next <= frame) break;
        frame = next;
    }
    return n;
}

template <unsigned Rows> struct Wakers {
    Waker row[Rows];
    uint32_t lost;          // no free row

    // KEY tells one from another within its kind and is not 0. NAMED(name, size) is asked once, by whoever comes first.
    template <typename Named> void add(uint32_t kind, uint64_t key, Named named)
    {
        const uint64_t full = key << 2 | kind;
        unsigned at = unsigned((full * 0x9e3779b97f4a7c15ull) >> 40) % Rows;
        for (unsigned n = 0; n < Rows; ++n, at = at + 1 < Rows ? at + 1 : 0) {
            Waker &w = row[at];
            uint64_t there = __atomic_load_n(&w.key, __ATOMIC_ACQUIRE);
            if (!there && __atomic_compare_exchange_n(&w.key, &there, full, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                w.kind = kind;
                named(w.name, sizeof w.name);
                __atomic_store_n(&w.ready, 1, __ATOMIC_RELEASE);
                there = full;
            }
            if (there != full) continue;
            (void)__atomic_add_fetch(&w.times, 1, __ATOMIC_RELAXED);
            return;
        }
        (void)__atomic_add_fetch(&lost, 1, __ATOMIC_RELAXED);
    }

    // A line for each: "t 12 kernel_task/baldur-idle +fffffe000712ab34". WHERE(key) makes an address of a function out of the key, 0 for none. PRINT is scnprintf.
    template <typename Where, typename Print> size_t text(char *out, size_t size, Where where, Print print) const
    {
        static constexpr char kLetter[] = {'t', 'c', 'd', '?'};
        size_t at = print(out, size, "%u without a row\n", __atomic_load_n(&lost, __ATOMIC_RELAXED));
        for (const Waker &w : row) {
            if (!__atomic_load_n(&w.ready, __ATOMIC_ACQUIRE)) continue;
            if (size - at < sizeof w.name + 40) break;              // whole lines only
            at += print(out + at, size - at, "%c %u %s", kLetter[w.kind & 3], __atomic_load_n(&w.times, __ATOMIC_RELAXED), w.name);
            if (const uint64_t pc = where(w.kind, w.key >> 2)) at += print(out + at, size - at, " +%llx", (unsigned long long)pc);
            at += print(out + at, size - at, "\n");
        }
        return at;
    }
};

}  // namespace baldur_idle

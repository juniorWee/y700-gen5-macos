// SPDX-License-Identifier: BSD-2-Clause-Patent
// Which interrupt line ended each wait, as text. The counters only grow: `sysctl` asks for every value twice (its size first), and two may look at the same time.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace baldur_idle {

constexpr unsigned kLines = 1024;

// "counting for 1234 ms; 27:500 3:20": every line that has woken a core, by its number. PRINT is scnprintf. Lines that no longer fit are left out as a whole.
template <typename Print> size_t wokeText(char *out, size_t size, const volatile uint32_t (&counts)[kLines], uint64_t ms, Print print)
{
    size_t at = print(out, size, "counting for %llu ms;", (unsigned long long)ms);
    for (unsigned line = 0; line < kLines; ++line) {
        const uint32_t n = __atomic_load_n(&counts[line], __ATOMIC_RELAXED);
        if (!n) continue;
        if (size - at < 18) break;                                  // " 1023:4294967295" and its end
        at += print(out + at, size - at, " %u:%u", line, n);
    }
    return at;
}

// What woke most between two looks: takes the busiest line out of COUNTS - BEFORE and returns it, kLines when there is none left. BEFORE then holds COUNTS.
struct WokeSince {
    uint32_t before[kLines] = {}, more[kLines] = {};
    void look(const volatile uint32_t (&counts)[kLines])
    {
        for (unsigned line = 0; line < kLines; ++line) {
            const uint32_t now = __atomic_load_n(&counts[line], __ATOMIC_RELAXED);
            more[line] = now - before[line], before[line] = now;
        }
    }
    unsigned busiest(uint32_t &times)
    {
        unsigned most = 0;
        for (unsigned line = 1; line < kLines; ++line)
            if (more[line] > more[most]) most = line;
        times = more[most], more[most] = 0;
        return times ? most : kLines;
    }
};

}  // namespace baldur_idle

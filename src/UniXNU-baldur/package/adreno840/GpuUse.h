// SPDX-License-Identifier: BSD-2-Clause-Patent
// How long the GPU worked for each connection: GpuUse.cpp, tests/gpu_use.cpp. Arithmetic only.
#pragma once
#include <stdint.h>

namespace baldur_use {

constexpr uint32_t kRows = 256;                 // open connections; one that finds no row works as ever and shows no time

struct Row {
    void *who = nullptr;                        // the connection; nullptr: free
    uint32_t range = 0;                         // its queues' upper half, never used again while the system runs
    bool changed = false;                       // since it was last told
    uint64_t us = 0, last = 0;                  // the GPU's time for it; when its newest job was given
};
struct Books {
    Row row[kRows];
    uint64_t busy = 0;                          // us since window() was last asked
    uint32_t jobs = 0;                          // and how many

    bool open(void *who, uint32_t range)
    {
        for (Row &r : row)
            if (!r.who) return r = Row{who, range, false, 0, 0}, true;
        return false;
    }
    bool close(void *who)
    {
        for (Row &r : row)
            if (r.who == who) return r = Row{}, true;
        return false;
    }
    void job(uint32_t range, uint64_t us, uint64_t given)
    {
        busy += us, ++jobs;
        for (Row &r : row)
            if (r.who && r.range == range) {
                r.us += us, r.last = given > r.last ? given : r.last, r.changed = true;
                return;
            }
    }
    uint32_t window(uint64_t us)                // how busy the GPU was in the last so many us, percent
    {
        const uint64_t part = us ? busy * 100 / us : 0;
        busy = 0, jobs = 0;
        return part > 100 ? 100 : uint32_t(part);       // a job counts when it ends, also one that began before
    }
};

}  // namespace baldur_use

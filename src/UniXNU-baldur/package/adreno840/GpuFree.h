// SPDX-License-Identifier: BSD-2-Clause-Patent
// Which freed graphics buffers wait in a queue and for how long: GpuFree.cpp, tests/gpu_free.cpp.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace baldur_free {

constexpr size_t kLeast = 256u << 10;           // a smaller buffer is given back at once: that is as quick as waking a thread
constexpr size_t kMost = size_t(384) << 20;     // no more than this waits; what comes on top is given back by its owner, as before
constexpr uint32_t kPlaces = 256;               // a power of two

template <typename Item> struct Queue {
    Item at[kPlaces];
    uint32_t in = 0, out = 0;
    size_t bytes = 0;                           // of the waiting ones and of the one being given back: memory that nobody can have yet

    bool put(const Item &item, size_t size)
    {
        if (size < kLeast || in - out == kPlaces || size > kMost - bytes) return false;
        at[in++ % kPlaces] = item, bytes += size;
        return true;
    }
    bool take(Item &item)
    {
        if (in == out) return false;
        item = at[out++ % kPlaces];
        return true;
    }
    void done(size_t size) { bytes -= size; }
};

}  // namespace baldur_free

// SPDX-License-Identifier: BSD-2-Clause-Patent
// On a dark panel the graphics chip rests: its lowest clock, and nobody asks for memory in its name. A job must never run like that. On 30 December 2026 a
// game that was started in the dark did: after twelve seconds the sound processor crashed, then the Wi-Fi chip fell silent, then the tablet stood still.
// So: whoever hands in a job says so before the first word of it is written and again when it is in the ring, and brings the memory back first; the clock
// thread rests the chip only while no job is on its way and none is waiting. Nothing here touches hardware (tests/dark_rest.cpp).
//
// Port: lock(), unlock()  between the two sides; the votes are sent under it
//       bool busy()       a job in the ring that is not finished
//       bool away()       the lowest clock and no memory. false: it could not be sent, all is as before
//       bool back()       a clock and memory a job can run with. false: as above
//       void tell()       wakes the clock thread, which takes over from here
#pragma once
#include <stdint.h>

namespace baldur_dark_rest {

class Rest {
public:
    bool rests() const { return __atomic_load_n(&rests_, __ATOMIC_ACQUIRE); }
    uint32_t woken() const { return __atomic_load_n(&woken_, __ATOMIC_RELAXED); }

    // The clock thread, on a dark panel. true: the chip rests now.
    template <class Port> bool rest(Port &port)
    {
        port.lock();
        bool can = rests();                                     // already: whoever comes now waits for the lock and wakes it
        if (!can) {
            // First said, then looked: a job on its way has either been counted already, or it sees this and waits for the lock.
            __atomic_store_n(&rests_, 1u, __ATOMIC_SEQ_CST);
            can = !__atomic_load_n(&coming_, __ATOMIC_SEQ_CST) && !port.busy() && port.away();
            if (!can) __atomic_store_n(&rests_, 0u, __ATOMIC_RELEASE);
        }
        port.unlock();
        return can;
    }
    // The clock thread: the panel is lit, or a job waits although its hand-in could not wake the chip. true: it does not rest any more.
    template <class Port> bool wake(Port &port)
    {
        port.lock();
        const bool up = !rests() || port.back();
        if (up) __atomic_store_n(&rests_, 0u, __ATOMIC_RELEASE);
        port.unlock();
        return up;
    }
    // Around each job, in the thread that hands it in. It may sleep.
    template <class Port> void comes(Port &port)
    {
        __atomic_fetch_add(&coming_, 1u, __ATOMIC_SEQ_CST);
        if (!__atomic_load_n(&rests_, __ATOMIC_SEQ_CST)) return;
        port.lock();
        const bool rested = rests();
        if (rested && port.back()) __atomic_store_n(&rests_, 0u, __ATOMIC_RELEASE);
        port.unlock();
        if (!rested) return;
        __atomic_fetch_add(&woken_, 1u, __ATOMIC_RELAXED);
        port.tell();
    }
    void given() { __atomic_fetch_sub(&coming_, 1u, __ATOMIC_SEQ_CST); }

private:
    uint32_t rests_ = 0, coming_ = 0, woken_ = 0;
};

}  // namespace baldur_dark_rest

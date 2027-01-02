// SPDX-License-Identifier: BSD-2-Clause-Patent
// A sleep's crash record (LastWords.h) is over when everybody is back, and not before: the radio may need longer than the sleep waits for it, and if the
// machine stops in that time the record is all there is. Turn: one asks another thread for something and waits, but not for ever; what was asked for and that
// somebody waits are one word, or an answer to the wish before would count for the new one. Away: who is not back yet.
#pragma once
#include <stdint.h>

namespace baldur_away {

class Turn {
    static constexpr uint32_t kWaits = 1, kWish = 2;
    uint32_t word_ = 0;
public:
    void ask(bool wish) { __atomic_store_n(&word_, kWaits | (wish ? kWish : 0), __ATOMIC_SEQ_CST); }
    bool wish() const { return (__atomic_load_n(&word_, __ATOMIC_SEQ_CST) & kWish) != 0; }
    bool waiting() const { return (__atomic_load_n(&word_, __ATOMIC_SEQ_CST) & kWaits) != 0; }
    // The one that was asked has done DID, and from now on STAYS is the wish. False: nobody waits for this: it was given up, or something else is wanted by now
    // (that one goes on waiting, and its wish stays).
    bool finish(bool did, bool stays)
    {
        uint32_t now = __atomic_load_n(&word_, __ATOMIC_SEQ_CST);
        do {
            if (((now & kWish) != 0) != did) return false;
        } while (!__atomic_compare_exchange_n(&word_, &now, stays ? kWish : 0, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST));
        return (now & kWaits) != 0;
    }
    // The one that waits goes on. True: it is still not done, and its finish will say false.
    bool giveUp() { return (__atomic_fetch_and(&word_, ~kWaits, __ATOMIC_SEQ_CST) & kWaits) != 0; }
};

class Away {
    uint32_t count_ = 0;
public:
    void begin() { __atomic_store_n(&count_, 1u, __ATOMIC_SEQ_CST); }           // the sleep itself
    void another() { __atomic_fetch_add(&count_, 1u, __ATOMIC_SEQ_CST); }
    bool back()                                                                 // true: that was the last one
    {
        uint32_t now = __atomic_load_n(&count_, __ATOMIC_SEQ_CST);
        while (now && !__atomic_compare_exchange_n(&count_, &now, now - 1, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {}
        return now == 1;
    }
};

}  // namespace baldur_away

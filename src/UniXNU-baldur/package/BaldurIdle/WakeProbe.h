// SPDX-License-Identifier: BSD-2-Clause-Patent
// For the lab: how far does the core get after the chip's deepest state? A sleep that never ends leaves nothing behind but the first alarm in the power
// chip, and that looks the same whether the core never ran again or ran and stopped at the first register it touched. So the core restarts the tablet at a
// point that is asked for: when the tablet comes back by itself, the core has been there. PSCI SYSTEM_RESET, the call that ends every restart here.
// Only after a real sleep: waits that end at once (an interrupt on its way, a refusal) happen in good sleeps too and say nothing.
#pragma once
#include <stdint.h>

namespace baldur_probe {

enum Point : uint32_t {
    None = 0,
    Returned = 1,       // the firmware has given the core back; nothing has been read or written yet but memory
    Looks = 2,          // it has taken the interrupt and is about to ask the power chips
    AlarmSet = 3,       // they have answered, and the next alarm is set
    Points = 3,
};
constexpr uint64_t kSeconds = 4;                                // the first alarm comes after 8

class Probe {
    bool slept_ = false;

public:
    volatile uint32_t asked = None;
    bool at(Point point) const { return slept_ && point != None && asked == point; }
    // The chip's state has ended after TICKS of a counter that runs HZ times a second.
    bool returned(uint64_t ticks, uint64_t hz)
    {
        slept_ = ticks >= kSeconds * hz;
        return at(Returned);
    }
};

}  // namespace baldur_probe

// SPDX-License-Identifier: BSD-2-Clause-Patent
// ChipDepth.h on this tablet: the chip's own count of how deep it rested.
#pragma once
#include "ChipDepth.h"

namespace baldur_depth {

struct Look {
    bool block, table;                      // which of the two sources answered
    Rest slept, place[kPlaces];             // the block by the shared memory; each place by the control processor's table
    Sleep other[kOtherCount];               // the chip's other processors
};

void start();                               // once, by baldur_idle_start: opens the sources on a thread of its own, publishes debug.baldur_depth
Look look();                                // from any thread, not from an interrupt
bool chargerSleeps();                       // now. Reads only, so the last core may ask too; false as well if the firmware counts nothing
void tell(const Look &before, const Look &after);   // to the log: what came in between

}  // namespace baldur_depth

// SPDX-License-Identifier: BSD-2-Clause-Patent
// The counter of unfinished starts (work/drivers/deploy/start/stage0.S). stage0 counts every start of macOS in one line of RAM that nobody else uses;
// after three starts that all ended early it starts Android instead. Here macOS says "this start was fine": it wipes the line after three minutes.
// The page lies in the 256 MiB that our UEFI reports as reserved ("Kernel" in MemoryMapLib.c), so it is not macOS's memory.
// baldur-start-counter=1: looks and logs; 2: wipes as well. Without stage0 there is no mark, and nothing is written.
#include "BaldurPlatform.h"

namespace {
constexpr uint64_t kPage = 0xd1fff000ull;                       // COUNTER in bootimage.py
constexpr uint32_t kMark[2] = {0x534e5855u, 0x54524154u};       // "UNXSTART"
constexpr unsigned kFineAfterSeconds = 180;
uint32_t gLevel;

void counterThread(void *, wait_result_t)
{
    BaldurPlatformWindow page;
    if (!page.open(kPage, 0x1000)) BP_LOG("start counter: page not mapped");
    else {
        const bool marked = page.rd(0) == kMark[0] && page.rd(4) == kMark[1];
        const uint32_t count = page.rd(8);
        BP_LOG("start counter: %s, start %u%s", marked ? "found" : "none", marked ? count : 0, marked && page.rd(12) != ~count ? " (damaged)" : "");
        if (marked && gLevel >= 2) {
            for (unsigned s = 0; s < kFineAfterSeconds && !baldur_platform_leaving(); ++s) IOSleep(1000);
            page.wr(0, 0);                                      // an orderly restart before that is fine as well
            BP_LOG("start counter: this start was fine");
        }
        page.close();
    }
    (void)thread_terminate(current_thread());
}
}  // namespace

void baldur_platform_start_counter(uint32_t level)
{
    gLevel = level;
    (void)baldur_platform_thread(counterThread, "baldur-start-counter");
}

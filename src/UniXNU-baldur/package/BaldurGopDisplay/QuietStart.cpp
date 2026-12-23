// SPDX-License-Identifier: BSD-2-Clause-Patent
// A quiet start: no text on the panel, a bar that fills on black until WindowServer's first picture. The kernel's text console keeps the
// panel all along (XNU patch 0127, boot argument baldur-quiet); it says when a display driver has taken it over, and then this ends for good.
// A start that brings no desktop within a minute gets its text back: what is printed from then on is on the panel again.
//
// baldur-quiet: 0 or absent: the log on the panel. 1: also a panic after the desktop has come is shown as text. 2: no log, a black panel.
// 3: with the bar.
#include <IOKit/IOLib.h>
#include <kern/clock.h>
#include <kern/thread_call.h>
#include <pexpert/pexpert.h>
#include "QuietBar.h"

extern "C" bool vc_quiet_draw(void (*draw)(uint32_t *, uint32_t, uint32_t, uint32_t, void *), void *context) __attribute__((weak_import));
extern "C" bool vc_quiet_end(void) __attribute__((weak_import));
extern "C" uint32_t baldur_panel_turn(void);                        // PanelTurn.cpp

using namespace baldur_quiet;

namespace {

constexpr uint32_t kStep = 50, kPatience = 60000;                   // ms
constexpr uint32_t kUsual = 6400;                                   // ms from here to the first picture: test 47, 0.9 s to 7.3 s
thread_call_t gStep;
uint64_t gStart;
uint32_t gTurn = 90, gDone, gLevel;
bool gEmpty = true;

void paint(uint32_t *pixels, uint32_t pitch, uint32_t width, uint32_t height, void *context)
{
    const Bar bar = {pixels, pitch, width, height, gTurn};
    const uint32_t to = *static_cast<uint32_t *>(context);
    if (gEmpty) bar.draw(0, kLong, kEmpty);
    gEmpty = false;
    if (to > gDone) bar.draw(gDone, to, kFull), gDone = to;
}

void step(thread_call_param_t, thread_call_param_t)
{
    uint64_t ns = 0, deadline = 0;
    absolutetime_to_nanoseconds(mach_absolute_time() - gStart, &ns);
    const uint32_t ms = uint32_t(ns / 1000000);
    if (ms >= kPatience) {
        if (vc_quiet_end()) IOLog("BALDUR Quiet: no desktop after %u s, the log is on the panel again\n", ms / 1000);
        return;
    }
    uint32_t to = kLong * progress(ms, kUsual) / 1000;
    if (gLevel == 3 && !vc_quiet_draw(paint, &to)) {
        IOLog("BALDUR Quiet: the desktop's first picture after %u ms, the bar was at %u of %u\n", ms, gDone, kLong);
        return;
    }
    clock_interval_to_deadline(gLevel == 3 ? kStep : kPatience, NSEC_PER_MSEC, &deadline);
    (void)thread_call_enter_delayed(gStep, deadline);
}

}  // namespace

extern "C" void baldur_quiet_start(void)
{
    (void)PE_parse_boot_argn("baldur-quiet", &gLevel, sizeof(gLevel));
    if (gLevel < 2 || gLevel > 3) return;
    if (!vc_quiet_draw || !vc_quiet_end) {
        IOLog("BALDUR Quiet: this kernel has no quiet console\n");
        return;
    }
    if (baldur_panel_turn() == 270) gTurn = 270;
    gStart = mach_absolute_time();
    gStep = thread_call_allocate(step, nullptr);
    if (gStep) (void)thread_call_enter(gStep);
}

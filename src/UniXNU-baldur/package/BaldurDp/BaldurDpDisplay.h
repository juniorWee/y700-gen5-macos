// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Between the hardware side (BaldurDp.cpp) and the display macOS sees (BaldurDpDisplay.cpp).
#include <stdint.h>

extern "C" {
// BaldurDpDisplay.cpp
void baldur_dp_display_publish(void);                               // returns at once; the display appears, unplugged, after the panel's
bool baldur_dp_display_ready(void);
bool baldur_dp_display_connect(const void *list, unsigned chosen, const uint8_t *edid, uint32_t edidBytes);     // list: ModeList
void baldur_dp_display_disconnect(void);                            // nobody draws or changes the picture any more when it returns
void baldur_dp_display_hold(bool on);                               // on: as above, but macOS keeps the display and waits
// BaldurDpFit.cpp: a picture of another size, mixed from its neighbours. tables: baldur_dp_fit_bytes() of zeroes, kept between calls.
uint32_t baldur_dp_fit_bytes(void);
bool baldur_dp_fit(void *tables, uint8_t *to, uint64_t toStride, uint32_t toW, uint32_t toH, const uint8_t *from, uint64_t fromStride, uint32_t fromW, uint32_t fromH,
                   const bool *going);
// BaldurDp.cpp
void baldur_dp_display_class(void);                                 // registers BaldurDpDisplay: its file's constructor, held back by the build script
void baldur_dp_request_mode(int index);
bool baldur_dp_mode_waits(void);                                    // one is asked for and not begun yet
uint8_t *baldur_dp_frame(unsigned which);                           // two of them, write-combined, kFrameBytes each
bool baldur_dp_show(unsigned which);                                // from the next refresh on; false: there is no picture now
bool baldur_dp_shown(void);                                         // the last baldur_dp_show() has happened
bool baldur_dp_refresh(uint64_t *since, uint64_t *left);            // ns from the last refresh and to the next; false: not known
// BaldurDp.cpp, baldur-dp-direct: the controller reads macOS's surface itself (BaldurDpDirect.h). All from the copy thread.
enum {kDirectShown, kDirectOff, kDirectNoWindow, kDirectNoPages, kDirectGone, kDirectLate, kDirectOutcomes};
unsigned baldur_dp_direct_level(void);                              // 0: copy; 1: direct where a picture fits; 2: and the processor's cache cleaned first
int baldur_dp_direct_show(void *memory, uint64_t offset, uint64_t stride, uint32_t width, uint32_t height, bool clean);  // memory: IOMemoryDescriptor
bool baldur_dp_direct_latched(void);                                // the controller reads the last picture shown and nothing older
void baldur_dp_direct_failed(const char *why);                      // no more direct pictures for this plug
void baldur_dp_direct_release(void);                                // the surfaces are let go of (unplugged)
void baldur_dp_direct_counts(uint32_t *mapped, uint32_t *faults);   // surfaces mapped so far; accesses the SMMU refused
const char *baldur_dp_direct_why(void);                             // why the display's stream does not translate, once that was refused; else null
}

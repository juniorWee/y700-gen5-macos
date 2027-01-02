// SPDX-License-Identifier: BSD-2-Clause-Patent
// The panel's scan-out: three buffers that the display controller changes between at a refresh, instead of one that is drawn into while it is
// shown; the refresh rate; fewer refreshes while nothing moves; the time of every refresh for macOS's frame clock.
//
// The boot loader has set the display up and it keeps running; only addresses and blanking are changed, and only after what is found there has
// been recognized. Every step that does not work out leaves the display as it was found: 120 Hz, one buffer.
//
// Boot arguments: baldur-hz=<rate> (165; 0: as the boot loader left it), baldur-modes=1 (macOS may choose 120, 90 or 60 Hz instead, PanelModes.h;
// 0 or absent: only the one rate), baldur-flip=0 (one buffer), baldur-idle=0 (always the full rate),
// baldur-panelsleep=<0..7> (PanelSleep.h: how deep the panel sleeps two seconds after it went dark; 0 or absent: only its light goes out; sysctl
// debug.baldur_panelsleep changes it), baldur-panel-start=1 (the glass wakes up from its reset, as Lenovo's Android does it: PanelStart.h; sysctl debug.baldur_panel_start),
// baldur-mdp=0 (do not raise the controller's clock), baldur-white=0 (white as the panel makes it, 7400 K; 1 or absent: D65; a larger number: three
// bytes of red, green, blue), baldur-night (macOS's Night Shift in the controller's colour matrix; 0 or absent: off, 1: only report what macOS
// sends, 2: follow it, 3: follow it relative to the first one sent, for a macOS that sends a warm one with Night Shift off). With baldur-hz=0 and baldur-flip=0 no register is touched at all.
//
// Registers: Linux drm/msm dpu1 (dpu_hw_sspp_v13.c, dpu_hw_ctl.c, dpu_hw_intf.c, dpu_13_0_kaanapali.h), dispcc-kaanapali.c. Order of the writes:
// UniXNU-iceland package/IcelandDpuDirect.cpp (same chip), tb323fu-linux patches 0065 and 0110 (same panel).
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <kern/thread_call.h>
#include <pexpert/pexpert.h>
#include <stdarg.h>
#include <string.h>
#include "../BaldurQcom/PlainIo.h"
#include "PanelColor.h"
#include "PanelModes.h"
#include "PanelNight.h"
#include "PanelPower.h"
#include "PanelScan.h"
#include "PanelSleep.h"
#include "PmicPin.h"
#include "PanelTiming.h"

extern "C" vm_offset_t ml_io_map(vm_offset_t phys, vm_size_t size);
extern "C" void baldur_screen_shows(void) __attribute__((weak_import));     // BaldurScreen.cpp
extern "C" void baldur_touch_rest(bool on) __attribute__((weak_import));    // BaldurTouch.cpp

using namespace baldur_panel;

namespace {

constexpr uint64_t kMdp = 0x9801000, kMdpBytes = 0x190000;          // device tree: mdp_phys 0x9800000, sde-off 0x1000
constexpr uint64_t kDsi[2] = {0x9ac0000, 0x9ac3000}, kDsiPhy[2] = {0x9ac1000, 0x9ac4000}, kDispCc = 0x9ba2000, kSmmu = 0x15000000;
constexpr uint64_t kTop = 0x9800000, kPort = 0x9b16000, kGcc = 0x100000, kGccDisplay = 0x27000;           // the display's first page, its port to the memory (vbif), its part of the chip's clocks
constexpr uint32_t kEngine[2] = {0x18e000, 0x18f000};               // INTF 1 and 2
constexpr uint32_t kEngines = 1u << 1 | 1u << 2;
enum : uint32_t {
    kFrames = 0xac, kLine = 0xb0, kCountOn = 0xa8,                  // INTF
    kCtl = 0x1f000, kCtlStep = 0x1000, kCtls = 6, kFlush = 0x18, kCtlEngines = 0xf4, kEngineFlush = 0x110,
    kStatus = 0x14, kClear = 0x18,                                  // interrupts, latched whether enabled or not
    kRec0 = 0x1000, kRec1 = 0x3000, kAddress = 0x4c, kStride = 0x5c, kShowing = 0x64,
    kDsiHold = 0x1e8,
    kClockCommand = 0x8164, kClockConfig = 0x8168, kPllMode = 0, kPllL = 0x10, kPllAlpha = 0x14,
};
constexpr uint32_t kUnderrun = 1u << 26 | 1u << 28;
struct Fetcher {uint32_t at, flush;};                               // SSPP: VIG 0-3, DMA 0-5
constexpr Fetcher kFetchers[] = {{0x2b000, 0}, {0x34000, 1}, {0x3d000, 2}, {0x46000, 18}, {0x97000, 11}, {0xa0000, 12}, {0xa9000, 24}, {0xb2000, 25}, {0xbb000, 13}, {0xc4000, 14}};

// Low memory nobody owns: XNU maps it like the panel's own (patch 0108). Linux: System RAM 0xa5a00000-0xc2000000; the Wi-Fi radio ends at 0xb8000000.
constexpr uint64_t kSpare[2] = {0xba000000, 0xbc000000};
constexpr uint64_t kSpareBytes = 0x2000000;

constexpr uint32_t kGuardLines = 90;                                // before a refresh: too late to change anything

volatile uint8_t *gMdp, *gDsi[2];
uint32_t gBase, gPitch, gBytes;                                     // of the boot loader's buffer
struct Pipe {uint32_t address, offset;} gPipes[8];
uint32_t gPipeCount, gFlushAt, gFlushBits;
void *gBuffer[3];
uint32_t gPhysical[3];

IOSimpleLock *gLock;                                                // registers and what follows, interrupts off
Rotation gRotation;
bool gFlips, gRateOk;
uint32_t gDrawing = Rotation::kNone;
uint64_t gHanded, gLastUse, gStuckAfter;
Registers gFound[2];
const Rate *gRate = &kRates[4];
uint32_t gHz, gLines, gLineClocks, gWanted;                         // gLines: of a frame, as it is set now
uint32_t gLevel;                                                    // 0: full rate, 1: 60 Hz, 2: slowest
Modes gModes = {1, {120}};                                          // what macOS is offered; one: no choice
uint32_t gMode;                                                     // the one that is on, or the one a sleeping panel will wake up with
IOLock *gChoice;                                                    // one request at a time; nullptr: no choice
uint32_t gFailed[kModes];                                           // how often in a row
uint32_t gAsked, gAnswered, gRefused;                               // the request's number << 8 | the mode; the last one that has been dealt with
uint32_t gFlipped, gUnderruns, gLate, gSlowed;

// The panel's sleep (PanelSleep.h). Who comes here while it sleeps finds a controller that takes everything at once and is always at its first line;
// what it is given is kept and handed to the real one when it wakes up. Only the thread below touches its registers meanwhile.
volatile uint32_t gAsleep, gDark, gDepth, gMonitors;                // gAsleep and gDark change under gLock. gDepth: as deep as wished
uint64_t gDarkSince;
thread_call_t gTick;
void (*gCallback)(void *);
void *gContext;
bool gArmed, gCounting;
uint64_t gRefresh;
IOService *gReport;

// The start is told again half a minute later and as a property: by the time a test can be looked at, the log's beginning is gone.
char gStory[3000];
uint32_t gStoryLength;
void note(const char *format, ...) __attribute__((format(printf, 1, 2)));
void note(const char *format, ...)
{
    char text[260];
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(text, sizeof text, format, arguments);
    va_end(arguments);
    IOLog("BALDUR Panel: %s", text);
    const uint32_t length = uint32_t(strlen(text));
    if (gStoryLength + length < sizeof gStory) memcpy(gStory + gStoryLength, text, length + 1), gStoryLength += length;
}

inline void barrier() { __asm__ volatile("dsb sy" ::: "memory"); }
inline uint32_t get(volatile uint8_t *base, uint32_t at) { return baldur_io::load32(reinterpret_cast<uintptr_t>(base) + at); }
inline void put(volatile uint8_t *base, uint32_t at, uint32_t value) { baldur_io::store32(reinterpret_cast<uintptr_t>(base) + at, value); }
inline uint32_t get(uint32_t at) { return get(gMdp, at); }
inline void put(uint32_t at, uint32_t value) { put(gMdp, at, value); }
inline volatile uint8_t *map(uint64_t at, uint64_t bytes) { return reinterpret_cast<volatile uint8_t *>(ml_io_map(at, bytes)); }

inline uint32_t line() { return gAsleep ? 0 : get(kEngine[0] + kLine) & 0xffff; }
constexpr uint32_t kCtlFlush = 1u << 17;                            // of the path itself: a change of the rate sets it too
inline bool taken() { return gAsleep || !(get(gFlushAt) & gFlushBits & ~kCtlFlush); }

uint64_t ticks(uint64_t ns)
{
    uint64_t t = 0;
    nanoseconds_to_absolutetime(ns, &t);
    return t;
}
uint64_t nanoseconds(uint64_t t)
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(t, &ns);
    return ns;
}
uint64_t lineTime(uint32_t lines) { return uint64_t(lines) * gLineClocks * 1000000000ull / kClocks; }   // ns

struct Locked {
    IOInterruptState state;
    Locked() : state(IOSimpleLockLockDisableInterrupt(gLock)) {}
    ~Locked() { IOSimpleLockUnlockEnableInterrupt(gLock, state); }
};

// Under gLock: waits until the controller is not about to start the next frame. At most a fifth of a millisecond, seldom.
void clearOfRefresh()
{
    for (uint32_t i = 0; i < 400 && line() + kGuardLines > gLines; ++i) IODelay(1);
}

void show(uint32_t physical)                                        // under gLock
{
    if (gAsleep) return;                                            // the newest one is shown when the panel wakes up
    for (uint32_t i = 0; i < gPipeCount; ++i) put(gPipes[i].address, physical + gPipes[i].offset);
    put(gFlushAt, get(gFlushAt) | gFlushBits);
}

// ---- where the picture comes from ---------------------------------------------------------------------------------------------------

// The controller's memory accesses go through the apps SMMU, stream 0x800. They must reach memory untranslated, as the boot loader's buffer does:
// no entry for the stream, one that bypasses, or a context bank that is switched off. A bank that translates is fine too when its table maps the two
// gigabytes below 4 GiB one to one: that is the DisplayPort driver's table (BaldurDp/BaldurDpDirect.h), which the monitor's stream, sharing this entry,
// takes at the monitor's first plug, and the plug can come before this start (a monitor attached at boot; log 162 had the monitor up before the panel).
bool oneToOneBelow4G(volatile uint8_t *context, uint32_t page, uint32_t bank)
{
    volatile uint8_t *second = map(kSmmu + page, 0x1000);         // the second global page: CBAR and CBA2R
    if (!second) return false;
    const uint32_t cbar = get(second, 4 * bank), wide = get(second, 0x800 + 4 * bank) & 1;
    if (((cbar >> 16) & 3) != 1 || !wide) return false;             // stage 1 with stage 2 bypassed, 64-bit registers: else the words below mean something else
    const uint32_t tcr = get(context, 0x30), low = get(context, 0x20);
    if ((tcr & 0x3f) != 32 || ((tcr >> 14) & 3) || (tcr & 0x80) || (low & 0x1f)) return false;   // T0SZ 32, 4 KiB granule, TTBR0 in use and aligned for its four entries
    const uint64_t table = uint64_t(get(context, 0x24) & 0xffff) << 32 | low;
    // The two words are read as the SMMU reads them, from memory: the display driver cleans its table to memory for the SMMU's sake, and these words are
    // written once, when the table is built, before the stream is ever routed to the bank (the route moves last), so a reading cannot catch them changing.
    volatile uint8_t *level1 = map(table, 0x1000);
    if (!level1) return false;
    for (uint32_t gb = 2; gb < 4; ++gb) {                           // 0x80000000 and 0xc0000000: one-gigabyte blocks mapping themselves, accessed, readable by all
        const uint64_t d = uint64_t(get(level1, gb * 8 + 4)) << 32 | get(level1, gb * 8);
        if ((d & 3) != 1 || (d & 0xffffc0000000ull) != uint64_t(gb) << 30 || !(d & (1ull << 10)) || !(d & (1ull << 6))) return false;
    }
    return true;
}
bool untranslated()
{
    volatile uint8_t *global = map(kSmmu, 0x1000);
    if (!global) return false;
    const uint32_t id0 = get(global, 0x20), id1 = get(global, 0x24), matches = id0 & 0xff, page = id1 >> 31 ? 0x10000 : 0x1000;
    const uint32_t firstBank = 1u << (((id1 >> 28) & 7) + 1);
    bool ok = true;
    uint32_t seen = 0;
    for (uint32_t i = 0; i < matches && i < 128; ++i) {
        const uint32_t smr = get(global, 0x800 + 4 * i);
        if (!(smr >> 31) || ((smr ^ 0x800) & ~(smr >> 16) & 0x7fff)) continue;
        const uint32_t route = get(global, 0xc00 + 4 * i), kind = (route >> 16) & 3, bank = route & 0xff;
        uint32_t control = 0, fault = 0;
        volatile uint8_t *context = nullptr;
        if (kind == 0) {
            context = map(kSmmu + uint64_t(firstBank + bank) * page, 0x1000);
            control = context ? get(context, 0) : 1;
            fault = context ? get(context, 0x58) : 0;
        }
        note("SMMU entry %u: match %#x route %#x bank control %#x fault %#x\n", i, smr, route, control, fault);
        bool fine = kind == 1 || (kind == 0 && !(control & 1));
        if (!fine && kind == 0 && context && oneToOneBelow4G(context, page, bank)) {
            note("SMMU entry %u: bank %u translates, the two gigabytes below 4 GiB one to one (the DisplayPort driver's table): fine\n", i, bank);
            fine = true;
        }
        ok = ok && fine;
        ++seen;
    }
    if (!seen) note("SMMU has no entry for the display (global control %#x)\n", get(global, 0));
    return ok;
}

bool findPipes()
{
    uint32_t ctl = 0, ctls = 0;
    for (uint32_t i = 0; i < kCtls; ++i) {
        const uint32_t at = kCtl + i * kCtlStep, engines = get(at + kCtlEngines);
        if (!(engines & kEngines)) continue;
        note("path %u feeds engines %#x, flush %#x, pipes %#x\n", i, engines, get(at + kFlush), get(at + 0xfc));
        ctl = at;
        ++ctls;
    }
    if (ctls != 1) {
        note("%u paths feed the panel, one expected\n", ctls);
        return false;
    }
    gFlushAt = ctl + kFlush;
    gFlushBits = kCtlFlush;
    for (const Fetcher &f : kFetchers)
        for (uint32_t rec = kRec0; rec <= kRec1; rec += kRec1 - kRec0) {
            const uint32_t address = get(f.at + rec + kAddress);
            if (address < gBase || address - gBase >= gBytes) continue;
            const uint32_t size = get(f.at + rec + 0x14), stride = get(f.at + rec + kStride) & 0xffff;
            note("pipe %#x reads %#x (now %#x), %ux%u at %#x, stride %u, format %#x\n", f.at + rec, address, get(f.at + rec + kShowing),
                  size & 0xffff, size >> 16, get(f.at + rec + 0x18), stride, get(f.at + rec));
            if (stride != gPitch || gPipeCount == sizeof gPipes / sizeof gPipes[0]) return false;
            gPipes[gPipeCount++] = {f.at + rec + kAddress, address - gBase};
            gFlushBits |= 1u << f.flush;
        }
    return gPipeCount != 0;
}

// Hands the controller the address it already has: does it take it within two refreshes? Nothing changes on the panel.
bool tryFlip()
{
    {
        Locked lock;
        clearOfRefresh();
        show(gBase);
    }
    for (uint32_t i = 0; i < 40; ++i) {
        if (taken()) return true;
        IOSleep(1);
    }
    return false;
}

bool startFlips()
{
    if (!findPipes() || !untranslated()) return false;
    if (!tryFlip()) {
        note("the controller does not take an address (flush %#x)\n", get(gFlushAt));
        return false;
    }
    if (gBytes > kSpareBytes) return false;
    gBuffer[0] = const_cast<uint8_t *>(map(gBase, gBytes));
    gPhysical[0] = gBase;
    if (!gBuffer[0]) return false;
    for (uint32_t i = 0; i < 2; ++i) {
        gBuffer[i + 1] = const_cast<uint8_t *>(map(kSpare[i], kSpareBytes));
        gPhysical[i + 1] = uint32_t(kSpare[i]);
        if (!gBuffer[i + 1]) return false;
        volatile uint64_t *at = static_cast<volatile uint64_t *>(gBuffer[i + 1]);
        for (uint32_t n = 0; n < gBytes / 8; ++n) at[n] = 0xff000000ff000000ull;
        barrier();
        for (uint32_t n = 0; n < gBytes / 8; n += 65536)
            if (at[n] != 0xff000000ff000000ull) {
                note("memory at %#llx does not hold what is written\n", kSpare[i]);
                return false;
            }
    }
    return true;
}

// ---- white and Night Shift ----------------------------------------------------------------------------------------------------------

// A matrix behind each of the two mixers, taken over with a refresh. The boot loader leaves everything there switched off; if it does not,
// the colours are left alone.
constexpr uint32_t kDspp[2] = {0x105000, 0x10d000}, kPcc = 0x1700, kLut = 0x17c0, kGamut = 0x1000, kMixers = 0x130, kDsppFlush = 0x13c;
constexpr uint32_t kColourFlush = 1u << 29;
bool gWhiteOk;
uint32_t gWhite = kAsMade, gWhiteD65 = kD65;
uint32_t gNight;                                                    // baldur-night
Colours gNightSent, gNightBase, gNightCoded = kPlain;               // what macOS sent last and first, as linear light; what is shown
uint32_t gNightCalls, gNightRefused, gNightShown, gNightTold;
bool gNightNew, gNightBased;
thread_call_t gNightCall;

// The white point's gains (kKeep: as they are) behind macOS's colours (nullptr: as they are).
constexpr uint32_t kKeep = ~0u;
void putWhite()                                                     // under gLock
{
    if (gAsleep || !gWhiteOk) return;
    clearOfRefresh();
    for (unsigned side = 0; side < 2; ++side) {
        for (unsigned out = 0; out < 3; ++out)
            for (unsigned in = 0; in < 3; ++in) put(kDspp[side] + kPcc + pccAt(out, in), nightWord(gNightCoded, gWhite, out, in));
        put(kDspp[side] + kPcc, gWhite != kAsMade || !(gNightCoded == kPlain));
        put(gFlushAt - kFlush + kDsppFlush + 4 * side, 1u << 4);
    }
    put(gFlushAt, get(gFlushAt) | kColourFlush);
}
bool setWhite(uint32_t gains, const Colours *night = nullptr)
{
    if (!gWhiteOk) return false;
    {
        Locked lock;
        if (night) gNightCoded = *night;
        if (gains != kKeep) gWhite = gains;
        putWhite();
        if (gAsleep) return true;
    }
    for (uint32_t i = 0; i < 80; ++i) {
        IOSleep(1);
        if (gAsleep || !(get(gFlushAt) & kColourFlush)) return true;
    }
    return false;
}

// For the log and as a property: what came last, in thousandths, and what the controller has, both halves of the panel.
void nightReport()
{
    Colours sent;
    uint32_t calls, refused;
    {
        Locked lock;
        sent = gNightSent;
        calls = gNightCalls;
        refused = gNightRefused;
    }
    char text[420];
    int n = snprintf(text, sizeof text, "level %u, %u matrices, %u not followed, shown %u times%s; last", gNight, calls, refused, gNightShown,
                     gNightBased ? ", relative to the first" : "");
    for (unsigned i = 0; i < 9; ++i) n += snprintf(text + n, sizeof text - size_t(n), "%s%d", i % 3 ? " " : i ? " | " : " ", int(sent.m[i / 3][i % 3] * 1000 / kUnit));
    for (unsigned side = 0; side < 2; ++side) {
        n += snprintf(text + n, sizeof text - size_t(n), "; half %u: %x", side, get(kDspp[side] + kPcc) & 1);
        for (unsigned i = 0; i < 9; ++i) n += snprintf(text + n, sizeof text - size_t(n), "%s%05x", i % 3 ? " " : i ? " | " : " ", get(kDspp[side] + kPcc + pccAt(i / 3, i % 3)));
    }
    if (gReport) gReport->setProperty("BaldurNight", text);
    if (calls != gNightTold) IOLog("BALDUR Night: %s\n", text);
    gNightTold = calls;
}

// macOS fades from one matrix to the next with many of them; whoever comes here last shows the newest.
void nightApply(thread_call_param_t, thread_call_param_t)
{
    Colours next;
    {
        Locked lock;
        if (!gNightNew) return;
        gNightNew = false;
        next = gNightSent;
    }
    if (gNight == 3) {
        const Colours sent = next;
        if (!gNightBased) gNightBase = sent, gNightBased = true;
        if (!relative(sent, gNightBase, next)) return;
        bool plain = true;
        for (unsigned i = 0; i < 9; ++i) {
            const int64_t off = next.m[i / 3][i % 3] - kPlain.m[i / 3][i % 3];
            plain = plain && off < kUnit / 500 && off > -kUnit / 500;
        }
        if (plain) next = kPlain;
    }
    const Colours coded = forCodedValues(next);
    if (gNight >= 2 && !(coded == gNightCoded) && setWhite(kKeep, &coded)) ++gNightShown;
    if (gNightCalls <= 6) nightReport();
}

void startWhite()
{
    uint32_t wanted = 1;
    (void)PE_parse_boot_argn("baldur-white", &wanted, sizeof wanted);
    if (!gFlushAt) return;
    const uint32_t mixers = get(gFlushAt - kFlush + kMixers);
    bool idle = (mixers & 0xff) == 3;
    for (unsigned side = 0; side < 2; ++side) {
        const uint32_t at = kDspp[side], matrix = get(at + kPcc), lut = get(at + kLut), gamut = get(at + kGamut);
        note("colours %u: matrix %#x (%#x %#x %#x), curve %#x, gamut %#x, mixers %#x\n", side, matrix, get(at + kPcc + pccAt(0, 0)), get(at + kPcc + pccAt(1, 1)),
              get(at + kPcc + pccAt(2, 2)), lut, gamut, mixers);
        idle = idle && !(matrix & 1) && !(lut & 1) && !(gamut & 1);
    }
    gWhiteOk = idle;
    (void)PE_parse_boot_argn("baldur-night", &gNight, sizeof gNight);
    if (gNight) gNightCall = thread_call_allocate_with_options(nightApply, nullptr, THREAD_CALL_PRIORITY_KERNEL, THREAD_CALL_OPTIONS_ONCE);
    if (wanted > 1) gWhiteD65 = wanted & 0xffffff;
    if (!idle || !wanted) return;
    const bool done = setWhite(gWhiteD65);
    const uint32_t blue = get(kDspp[1] + kPcc + pccAt(2, 2));
    note("white %#x: %s, enable %#x %#x, blue reads %#x\n", gWhiteD65, done ? "taken" : "NOT taken", get(kDspp[0] + kPcc), get(kDspp[1] + kPcc), blue);
}

// ---- how often ----------------------------------------------------------------------------------------------------------------------

void read(Registers &r, unsigned side)
{
    for (uint32_t i = 0; i < kIntfCount; ++i) r.intf[i] = get(kEngine[side] + kIntfOffset[i]);
    for (uint32_t i = 0; i < kDsiCount; ++i) r.dsi[i] = get(gDsi[side], kDsiOffset[i]);
}

// Both links at once, in the upper half of a frame; the controller takes them over together at the next refresh.
bool setTiming(const Rate &rate, uint32_t lines)
{
    if (!gFlushAt) return false;
    for (uint32_t tries = 0; tries < 8; ++tries) {
        // A slowed frame is a long one: its end is as far away as in a short one until much later. A finger must not wait for the next frame.
        const uint32_t late = gLines > 3120 ? gLines - 1320 : 1800;
        for (uint32_t i = 0; i < 6000 && (line() < 200 || line() > late); ++i) IODelay(10);
        Locked lock;
        const uint32_t at = line();
        if (at < 200 || at > late + 200) continue;
        for (volatile uint8_t *dsi : gDsi) put(dsi, kDsiHold, 1);
        for (unsigned side = 0; side < 2; ++side) {
            const Registers r = timing(gFound[side], rate, lines);
            for (uint32_t i = 0; i < kIntfCount; ++i)
                if (r.intf[i] != get(kEngine[side] + kIntfOffset[i])) put(kEngine[side] + kIntfOffset[i], r.intf[i]);
            for (uint32_t i = 0; i < kDsiCount; ++i) put(gDsi[side], kDsiOffset[i], r.dsi[i]);
        }
        for (volatile uint8_t *dsi : gDsi) put(dsi, kDsiHold, 0);
        put(gFlushAt - kFlush + kEngineFlush, kEngines);
        put(gFlushAt, get(gFlushAt) | 1u << 31 | kCtlFlush);
        gRate = &rate;
        gLines = lines;
        gLineClocks = lineClocks(rate);
        return true;
    }
    return false;
}

// Frames in the given time and how many of them the controller was too slow for.
Measured measure(uint32_t ms)
{
    // From the first frame that begins to the last one: counting what fits into the time would be a whole frame off, 7 Hz.
    const uint64_t end = mach_absolute_time() + ticks(uint64_t(ms) * 1000000);
    uint32_t first = 0, seen = get(kEngine[0] + kFrames), bad = 0;
    uint64_t start = 0, last = 0;
    put(kClear, kUnderrun);
    while (mach_absolute_time() < end) {
        IOSleep(1);
        const uint32_t now = get(kEngine[0] + kFrames);
        if (now == seen) continue;
        seen = now;
        last = mach_absolute_time();
        if (!start) start = last, first = now;
        if (get(kStatus) & kUnderrun) ++bad, put(kClear, kUnderrun);
    }
    const uint32_t frames = start ? seen - first : 0;
    const uint64_t ns = nanoseconds(last - start);
    return {ns ? uint32_t(uint64_t(frames) * 1000000000000ull / ns) : 0, frames, bad};
}

Supplies gSupplies;

// The controller's core clock: the vendor's driver runs it at 600 MHz for 165 Hz and at 532 for 120 (measured on Android). Raised only when it is
// the PLL and divider that are expected, after the rail has acknowledged more voltage.
void raiseClock()
{
    volatile uint8_t *cc = map(kDispCc, 0x9000);
    if (!cc) return;
    const uint32_t config = get(cc, kClockConfig), mode = get(cc, kPllMode), l = get(cc, kPllL), alpha = get(cc, kPllAlpha), now = coreClock(config, l, alpha);
    note("controller clock %u Hz (config %#x command %#x, PLL mode %#x l %#x alpha %#x)\n", now, config, get(cc, kClockCommand), mode, l, alpha);
    uint32_t wanted = 600000000, allowed = 1;
    (void)PE_parse_boot_argn("baldur-mdp", &allowed, sizeof allowed);
    if (allowed > 1 && allowed <= 650) wanted = allowed * 1000000;
    if (!allowed || now < 300000000 || now >= wanted || !(mode >> 31)) return;
    if (!gSupplies.ask(true)) {
        note("no answer to the request for more voltage, clock left as it is\n");
        return;
    }
    uint32_t newL = 0, newAlpha = 0;
    pllFor(wanted, config, newL, newAlpha);
    bool latched = false, locked = false;
    {
        Locked lock;                                                // Linux __alpha_pll_trion_set_rate, on a running PLL
        put(cc, kPllL, (l & 0xffff0000) | newL);
        put(cc, kPllAlpha, newAlpha);
        put(cc, kPllMode, get(cc, kPllMode) | 1u << 14);
        IODelay(1);
        latched = get(cc, kPllMode) & 1u << 13;
        put(cc, kPllMode, get(cc, kPllMode) & ~(1u << 14));
        for (uint32_t i = 0; i < 200 && !locked; ++i) IODelay(1), locked = get(cc, kPllMode) >> 31;
        IODelay(100);
    }
    note("controller clock now %u Hz (latched %d, locked %d)\n", coreClock(config, get(cc, kPllL), get(cc, kPllAlpha)), latched, locked);
}

void startRate()
{
    for (unsigned side = 0; side < 2; ++side) {
        read(gFound[side], side);
        const Registers &r = gFound[side];
        note("engine %u: hsync %#x period %u pulse %u lines %u..%u, h %#x %#x %#x %#x fetch %u; link %#x %#x %#x %#x %#x\n", side + 1, r.intf[kIntfHsync],
              r.intf[kIntfPeriod], r.intf[kIntfPulse], r.intf[kIntfStart], r.intf[kIntfEnd], r.intf[kIntfH], r.intf[kIntfActiveH], r.intf[kIntfDataH],
              r.intf[kIntfActiveDataH], r.intf[kIntfFetch], r.dsi[0], r.dsi[1], r.dsi[2], r.dsi[3], r.dsi[4]);
    }
    const bool known = asExpected(gFound[0]) && asExpected(gFound[1]);
    const Measured found = measure(100);
    gCounting = found.frames > 3;
    note("found at %u mHz, %u of %u frames late%s\n", found.milliHertz, found.bad, found.frames, known ? "" : "; timing not recognized");
    gRateOk = known && gCounting && gFlushAt;
    uint32_t wanted = 165;
    (void)PE_parse_boot_argn("baldur-hz", &wanted, sizeof wanted);
    if (!gRateOk || !wanted) return;
    if (wanted > 120) raiseClock();
    for (const Rate &rate : kRates) {
        if (rate.hz > wanted || (rate.hz == 120 && gRate->hz == 120)) continue;
        if (rate.hz < 120 && wanted >= 120) break;
        if (!setTiming(rate, frameLines(rate))) break;
        IOSleep(60);
        const Measured now = measure(150);
        note("%u Hz: measured %u mHz, %u of %u frames late\n", rate.hz, now.milliHertz, now.bad, now.frames);
        const uint32_t due = milliHertz(lineClocks(rate), frameLines(rate));
        if (!now.bad && now.milliHertz + 6000 > due && now.milliHertz < due + 6000) return;
    }
    if (gRate->hz != 120) (void)setTiming(kRates[4], frameLines(kRates[4]));
}

void says(uint32_t mode)                                            // what macOS gets for an answer, and its frame clock with it
{
    __atomic_store_n(&gHz, gModes.hz[mode], __ATOMIC_RELEASE);
    __atomic_store_n(&gMode, mode, __ATOMIC_RELEASE);
}

// Another rate, because macOS asks for it: only from the thread below, as every change of the timing after the start.
void choose(uint32_t mode)
{
    struct Panel {
        static bool set(const Rate &rate)
        {
            if (!setTiming(rate, frameLines(rate))) return false;
            IOSleep(60);                                            // the slowest frame there is, and one more
            return true;
        }
        static Measured look() { return measure(120); }
    } panel;
    const Rate &from = *gRate, &to = *rateOf(gModes.hz[mode]);      // gMode may be `to` already: chosen while the panel slept
    const uint64_t begin = mach_absolute_time();
    Measured seen;
    const bool good = change(panel, from, to, seen);
    __atomic_store_n(&gLevel, 0, __ATOMIC_RELEASE);
    if (good) gFailed[mode] = 0;
    else ++gRefused, ++gFailed[mode];
    uint32_t on = mode;
    for (uint32_t i = 0; !good && i < gModes.count; ++i)
        if (gModes.hz[i] == from.hz) on = i;
    says(on);
    IOLog("BALDUR Panel: macOS chooses %u Hz: measured %u mHz, %u of %u frames late, %s after %llu ms\n", to.hz, seen.milliHertz, seen.bad, seen.frames,
          good ? "done" : "NOT taken, the old rate again", nanoseconds(mach_absolute_time() - begin) / 1000000);
}

// ---- the refresh clock --------------------------------------------------------------------------------------------------------------

void nextTick(uint64_t at) { (void)thread_call_enter_delayed_with_leeway(gTick, nullptr, at, 0, THREAD_CALL_DELAY_USER_CRITICAL); }

void tick(thread_call_param_t, thread_call_param_t)
{
    if (!__atomic_load_n(&gArmed, __ATOMIC_ACQUIRE)) return;
    uint32_t at, lines;
    uint64_t now;
    {
        Locked lock;
        lines = gLines;
        at = line();
        if (at < lines && lines - at < 100) {                       // a little early
            for (uint32_t i = 0; i < 300 && line() >= at; ++i) IODelay(1);
            at = line();
        }
        now = mach_absolute_time();
    }
    if (at > lines) at = 0;
    if (at > lines - lines / 4) {                                   // much too early: the rate has just changed
        nextTick(now + ticks(lineTime(lines - at)));
        return;
    }
    const uint64_t refresh = now - ticks(lineTime(at));
    __atomic_store_n(&gRefresh, refresh, __ATOMIC_RELEASE);
    if (at > lines / 8) ++gLate;
    nextTick(refresh + ticks(lineTime(lines)));
    if (gCallback) gCallback(gContext);
}

// ---- the panel's sleep ---------------------------------------------------------------------------------------------------------------

// The glass's reset line, pin 10 of the power chip with the number 5 (pmh0110_f_e0; panel node in this tablet's device tree, tb323fu-linux baldur-display.dtsi).
// The boot loader leaves it high. It is only used for a start from the reset (PanelStart.h), and only once it has been seen to be that: an output, high.
struct ResetLine {
    static constexpr uint32_t kBlock = 5u << 8 | (0x8800 + 0x100 * (10 - 1)) >> 8;
    baldur_pmic::OutputPin pin;
    volatile uint8_t *channel = nullptr;
    uint32_t get(uint32_t at) const { return baldur_io::load32(reinterpret_cast<uintptr_t>(channel + at)); }
    void put(uint32_t at, uint32_t value) const { baldur_io::store32(reinterpret_cast<uintptr_t>(channel + at), value); }
    static void microsecond() { IODelay(1); }
    bool find()                                                     // once, from the panel's thread
    {
        if (channel) return true;
        static uint32_t tries;
        if (tries++) return false;
        volatile uint32_t *const core = reinterpret_cast<volatile uint32_t *>(map(0x0c400000, 0x1000)), *const blocks = reinterpret_cast<volatile uint32_t *>(map(0x0c403000, 0x8000)),
                          *const owners = reinterpret_cast<volatile uint32_t *>(map(0x0c42a000, 0x8000));
        if (!core || !blocks || !owners || core[0] >> 28 != 8) return false;
        const int n = baldur_pmic::channelOf(kBlock, core[1] & 0x1fff, [=](uint32_t i) { return blocks[i]; }, [=](uint32_t i) { return owners[i]; });
        const uint64_t at = 0x0c900000 + 0x200 * uint64_t(n < 0 ? 0 : n);
        volatile uint8_t *const page = n < 0 ? nullptr : map(at & ~0xfffull, 0x1000);
        channel = page ? page + (at & 0xfff) : nullptr;
        const bool good = channel && pin.look(*this) && (pin.level & pin.kHigh);
        IOLog("BALDUR Panel: the glass's reset line: channel %d, type %#x mode %#x level %#x enable %#x: %s\n", n, pin.type, pin.mode, pin.level, pin.enable, good ? "usable" : "NOT used");
        if (!good) channel = nullptr;
        return good;
    }
} gResetLine;
uint32_t gAnew;                                                     // baldur-panel-start=1, debug.baldur_panel_start

struct Hardware {                                                   // for PanelSleep.h
    volatile uint8_t *clocks, *senders[2], *first, *port, *main;    // the last three: for the domain (PanelDomain.h)
    uint32_t *kept;
    volatile uint32_t *word;                                        // behind the second picture, where the controller and the links read as well
    uint32_t mdp(uint32_t at) { return get(at); }
    void mdp(uint32_t at, uint32_t value) { put(at, value); }
    uint32_t dsi(uint32_t side, uint32_t at) { return get(gDsi[side], at); }
    void dsi(uint32_t side, uint32_t at, uint32_t value) { put(gDsi[side], at, value); }
    uint32_t cc(uint32_t at) { return get(clocks, at); }
    void cc(uint32_t at, uint32_t value) { put(clocks, at, value); }
    uint32_t phy(uint32_t side, uint32_t at) { return get(senders[side], at); }
    void phy(uint32_t side, uint32_t at, uint32_t value) { put(senders[side], at, value); }
    uint32_t top(uint32_t at) { return get(first, at); }
    void top(uint32_t at, uint32_t value) { put(first, at, value); }
    uint32_t bus(uint32_t at) { return get(port, at); }
    void bus(uint32_t at, uint32_t value) { put(port, at, value); }
    uint32_t gcc(uint32_t at) { return get(main, at - kGccDisplay); }
    void gcc(uint32_t at, uint32_t value) { put(main, at - kGccDisplay, value); }
    uint32_t *room(uint32_t words)                                  // by the panel's thread, always as many; mapped only when it is asked for
    {
        if (!first) first = map(kTop, 0x1000);
        if (!port) port = map(kPort, 0x1000);
        if (!main) main = map(kGcc + kGccDisplay, 0x1000);
        if (!kept) kept = static_cast<uint32_t *>(IOMallocData(words * sizeof(uint32_t)));
        return first && port && main ? kept : nullptr;
    }
    bool supply(bool lit) { return gSupplies.ask(lit); }
    bool supplied() { return gSupplies.own() || gSupplies.ask(true); }
    bool path(bool lit) { return gSupplies.path(lit); }
    void us(uint32_t n) { IODelay(n); }
    void ms(uint32_t n) { IOSleep(n); }
    uint32_t command(const uint8_t *bytes, uint32_t length)         // whole words, one page at most
    {
        for (uint32_t i = 0; i < length / 4; ++i) {
            uint32_t one;
            memcpy(&one, bytes + 4 * i, sizeof one);
            word[i] = one;
        }
        barrier();
        return gPhysical[1] + kSpareBytes - 4096;
    }
    bool anew() { return __atomic_load_n(&gAnew, __ATOMIC_ACQUIRE) && gResetLine.find(); }
    bool line(bool high) { return gResetLine.pin.set(gResetLine, high); }
    void restart()
    {
        Locked lock;
        gAsleep = 0;
        gRotation.settle(true);
        if (gFlips) show(gPhysical[gRotation.shown]);
        putWhite();
        put(gFlushAt - kFlush + kEngineFlush, kEngines);
        put(gFlushAt, get(gFlushAt) | 1u << 31 | kCtlFlush);
    }
} gHardware;
PanelSleep<Hardware> gSleep(gHardware);
uint32_t gTriesUp, gTriesDown, gNapsTold;
constexpr uint32_t kQuickTries = 10;                                // to wake up: then only every other second, and one line in thirty

// After the display's domain was off: what was gone, and what this driver does not know. Said again only when it is another answer.
void powerStory()
{
    const Domain<Hardware> &p = gSleep.power();
    static uint32_t before[4];
    const uint32_t now[4] = {p.settings, p.lost, p.stubborn, p.others};
    if (!memcmp(before, now, sizeof now)) return;
    memcpy(before, now, sizeof now);
    char text[160] = "";
    for (uint32_t i = 0, n = 0; i < p.names && n < sizeof text; ++i) n += uint32_t(snprintf(text + n, sizeof text - n, " %u:%x", p.named[i] >> 28, p.named[i] & 0xfffffff));
    IOLog("BALDUR Panel: the display's power was off: %u words compared, %u written again, %u do not take it, %u unknown ones differ:%s\n", now[0], now[1], now[2], now[3], text);
}

// By the thread below, every time it looks. true: the panel sleeps, and nothing else is to be done with it.
bool nap()
{
    const uint32_t deep = __atomic_load_n(&gDepth, __ATOMIC_ACQUIRE), most = __atomic_load_n(&gMonitors, __ATOMIC_ACQUIRE) ? uint32_t(kLinks) : uint32_t(kDeepest);
    const uint64_t from = mach_absolute_time();
    uint32_t wanted;
    {
        Locked lock;
        wanted = !gDark || (!gSleep.depth && from - gDarkSince < ticks(2000000000)) ? 0 : deep < most ? deep : most;
        if (!gSleep.depth && (!wanted || gTriesDown >= 3)) return false;
        if (wanted) gAsleep = 1;
    }
    if (gSleep.depth && wanted) {
        if (gSleep.depth != wanted) gSleep.deeper(wanted);
        return true;
    }
    const bool up = !wanted;
    if (!up && baldur_touch_rest) baldur_touch_rest(true);          // it is told while pictures still come
    const bool dark = gSleep.depth == kDomain;
    const bool done = up ? gSleep.up() : gSleep.down(wanted);
    if (up && dark) powerStory();
    if (!up && !done) {
        {
            Locked lock;
            if (gDark) ++gTriesDown;                                // three tries in one dark spell (baldur_panel_lit)
        }
        gHardware.restart();                                        // the engines still run: this is a picture as any other
        if (baldur_screen_shows) baldur_screen_shows();             // whoever lit it meanwhile was told to wait for this
    }
    if (up && !done && gTriesUp >= kQuickTries ? !(gTriesUp % 30) : ++gNapsTold <= 40 || !done)
        IOLog("BALDUR Panel: %s, depth %u, after %llu ms; %u times asleep, %u steps failed%s%s\n", up ? done ? "awake" : "does NOT wake up" : done ? "asleep" : "does NOT sleep",
              gSleep.depth, nanoseconds(mach_absolute_time() - from) / 1000000, gSleep.sleeps, gSleep.failures, gSleep.failed ? ", last " : "", gSleep.failed ? gSleep.failed : "");
    if (up) {
        gTriesUp = done ? 0 : gTriesUp + 1;
        __atomic_store_n(&gLastUse, mach_absolute_time(), __ATOMIC_RELEASE);
        if ((done || gTriesUp == 3) && baldur_screen_shows) baldur_screen_shows();      // the light, also when it does not work out: then it is seen
    }
    if (up == done && baldur_touch_rest) baldur_touch_rest(false);  // awake: it wakes up with it, while the light is already on
    return !up == done;
}

void startSleep()
{
    uint32_t depth = 0;
    (void)PE_parse_boot_argn("baldur-panelsleep", &depth, sizeof depth);
    (void)PE_parse_boot_argn("baldur-panel-start", &gAnew, sizeof gAnew);
    gHardware.clocks = map(kDispCc, 0xc000);
    for (uint32_t side = 0; side < 2; ++side) gHardware.senders[side] = map(kDsiPhy[side], 0x1000);
    if (!gFlips || !gCounting || !gHardware.clocks || !gHardware.senders[0] || !gHardware.senders[1] || gBytes > kSpareBytes - 4096) return;        // not recognized, or no room for the commands
    gHardware.word = reinterpret_cast<volatile uint32_t *>(static_cast<uint8_t *>(gBuffer[1]) + kSpareBytes - 4096);
    gDepth = depth > kDeepest ? uint32_t(kDeepest) : depth;
}

// ---- fewer refreshes while nothing moves --------------------------------------------------------------------------------------------

void keep(void *, wait_result_t)
{
    uint32_t idle = 1;
    (void)PE_parse_boot_argn("baldur-idle", &idle, sizeof idle);
    uint64_t reported = 0;
    uint32_t round = 0;
    for (;;) {
        const bool asleep = gSleep.depth;                           // then nothing happens by itself: seldom, for the lost and the forgotten
        const bool tired = gTriesUp >= kQuickTries;
        assert_wait_timeout(&gLastUse, THREAD_UNINT, tired ? 2000 : asleep ? 10000 : 250, NSEC_PER_MSEC);
        if (asleep && !gDark && !tired) thread_wakeup(&gLastUse);            // lit since it was looked at: this very wait is over
        (void)thread_block(THREAD_CONTINUE_NULL);
        if (nap()) continue;                                        // a rate chosen while it sleeps is its first work when it is awake
        if (const uint32_t asked = __atomic_load_n(&gAsked, __ATOMIC_ACQUIRE); asked != gAnswered) {
            choose(asked & 0xff);
            __atomic_store_n(&gAnswered, asked, __ATOMIC_RELEASE);
        }
        const uint64_t now = mach_absolute_time(), last = __atomic_load_n(&gLastUse, __ATOMIC_ACQUIRE);
        const uint64_t quiet = now > last ? nanoseconds(now - last) : 0;
        const bool busy = __atomic_load_n(&gArmed, __ATOMIC_ACQUIRE);
        const uint32_t level = !idle || !gRateOk || busy || quiet < 2000000000ull ? 0 : quiet < 30000000000ull ? 1 : 2;
        const Rate &rate = *rateOf(gModes.hz[gMode]);
        const uint32_t lines = levelLines(rate, level);
        const bool same = &rate == gRate && lines == gLines;        // 60 Hz is not slowed to 60 Hz
        if (gRateOk && (level != gLevel || !same) && (same || setTiming(rate, lines))) {
            if (level && !gLevel && !same) ++gSlowed;
            __atomic_store_n(&gLevel, level, __ATOMIC_RELEASE);
        }
        if (get(kStatus) & kUnderrun) {
            if (++gUnderruns <= 20) IOLog("BALDUR Panel: the controller was too slow for a frame, looks with that: %u\n", gUnderruns);
            put(kClear, kUnderrun);
        }
        if (now - reported > ticks(10000000000ull)) {
            reported = now;
            char text[260];
            int length = snprintf(text, sizeof text, "%u Hz, now %u lines, flips %d: %u shown, %u replaced; %u late periods, %u late ticks, slowed %u times", gRate->hz, gLines,
                                  gFlips, gFlipped, gRotation.replaced, gUnderruns, gLate, gSlowed);
            if (gModes.count > 1) snprintf(text + length, sizeof text - size_t(length), "; mode %u of %u, chosen %u times, %u not taken", gMode, gModes.count, gAnswered >> 8, gRefused);
            if (gReport) gReport->setProperty("BaldurPanel", text);
            if (gNight) nightReport();
            if (++round == 1 && gReport) gReport->setProperty("BaldurPanelStart", gStory);
            if (round == 4) {
                char *line = gStory;
                for (char *end = line; *end; ++end)
                    if (*end == '\n') {
                        *end = 0;
                        IOLog("BALDUR Panel: start: %s\n", line);
                        line = end + 1;
                    }
            }
            if (round == 4 || round == 12 || !(round % 60)) IOLog("BALDUR Panel: %s\n", text);
        }
    }
}

}  // namespace

// Once, before the display is offered to macOS. base: the boot loader's buffer.
extern "C" void baldur_scan_start(uint64_t base, uint32_t pitch, uint32_t height, IOService *report)
{
    if (gLock || base >> 32) return;
    gBase = uint32_t(base);
    gPitch = pitch;
    gBytes = pitch * height;
    gReport = report;
    uint32_t flips = 1, wanted = 165;
    (void)PE_parse_boot_argn("baldur-flip", &flips, sizeof flips);
    (void)PE_parse_boot_argn("baldur-hz", &wanted, sizeof wanted);
    if (!flips && !wanted) return;
    gHz = 120;
    gLines = frameLines(kRates[4]);
    gLineClocks = lineClocks(kRates[4]);
    note("looking at the display controller\n");
    IOSimpleLock *lock = IOSimpleLockAlloc();
    gMdp = map(kMdp, kMdpBytes);
    gDsi[0] = map(kDsi[0], 0x1000);
    gDsi[1] = map(kDsi[1], 0x1000);
    if (!lock || !gMdp || !gDsi[0] || !gDsi[1]) return;
    gLock = lock;
    if (!(get(kEngine[0]) & 1) || !(get(kEngine[1]) & 1)) {
        note("engines %#x %#x are not both running\n", get(kEngine[0]), get(kEngine[1]));
        return;
    }
    const bool canFlip = startFlips();
    startRate();
    startWhite();
    gHz = gRate->hz;
    uint32_t choice = 0;
    (void)PE_parse_boot_argn("baldur-modes", &choice, sizeof choice);
    gModes = offered(gHz, false);
    if (choice & 1 && gRateOk && wanted && (gChoice = IOLockAlloc())) gModes = offered(gHz, true);
    gFlips = flips && canFlip;
    gStuckAfter = ticks(200000000);
    gLastUse = mach_absolute_time();
    startSleep();
    if (gCounting) gTick = thread_call_allocate_with_priority(tick, nullptr, THREAD_CALL_PRIORITY_KERNEL_HIGH);
    thread_t thread = nullptr;
    if (kernel_thread_start(keep, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    note("%u Hz, %s, %u rates to choose from\n", gHz, gFlips ? "three buffers" : "one buffer", gModes.count);
}

// What macOS is offered (NativeLegacyDisplay.cpp, publishDisplayAttributes): how many rates, the first one is today's.
extern "C" uint32_t baldur_scan_modes(uint32_t *hz, uint32_t room)
{
    for (uint32_t i = 0; i < gModes.count && i < room; ++i) hz[i] = gModes.hz[i];
    return gModes.count;
}

extern "C" uint32_t baldur_scan_mode(void) { return __atomic_load_n(&gMode, __ATOMIC_ACQUIRE); }

// The panel sleeps: it takes the rate as a Mac's own display does, and wakes up with it. Only then can it be seen whether it runs; if not, the old one
// is on again and baldur_scan_mode() says so.
static bool takenAsleep(uint32_t mode)
{
    Locked lock;
    if (gAsleep) says(mode);
    return gAsleep;
}

// macOS has chosen (NativeLegacyDisplay.cpp, setDigitalOutMode): returns when the panel runs at that rate, true, or at the old one again, false. A fifth
// of a second as a rule. The thread above needs a second and a half at most (setTiming gives up after half a second), so nothing comes after the answer.
extern "C" bool baldur_scan_choose(uint32_t mode)
{
    if (!gChoice || mode >= gModes.count) return mode == 0 && gModes.count == 1;
    IOLockLock(gChoice);
    if (mode != baldur_scan_mode() && (!mode || gFailed[mode] < kTries)) {
        const uint32_t ask = ((gAsked >> 8) + 1) << 8 | mode;
        __atomic_store_n(&gLastUse, mach_absolute_time(), __ATOMIC_RELEASE);
        __atomic_store_n(&gAsked, ask, __ATOMIC_RELEASE);
        for (uint32_t i = 0; i < 300 && __atomic_load_n(&gAnswered, __ATOMIC_ACQUIRE) != ask && !takenAsleep(mode); ++i) {
            if (i < 10) thread_wakeup(&gLastUse);                   // it may just have been about to wait
            IOSleep(10);
        }
    }
    const bool done = mode == baldur_scan_mode();
    IOLockUnlock(gChoice);
    return done;
}

// From the menu (through BaldurBacklight): white as D65 or as the panel makes it.
extern "C" bool baldur_panel_white(bool d65)
{
    if (!gLock) return false;
    const bool done = setWhite(d65 ? gWhiteD65 : kAsMade);
    IOLog("BALDUR Panel: white %s%s\n", d65 ? "D65" : "as made", done ? "" : ", not taken");
    return done;
}

// macOS's colour matrix (PanelNight.h), from the display's vtable (GopDisplayStart.cpp), inside its command gate: here it is only remembered.
// true: it is or will be shown, also when it is one that is not followed (a blanked screen).
extern "C" bool baldur_panel_night(const uint64_t (*matrix)[3][3])
{
    if (!gNightCall || !matrix) return false;
    Colours colours;
    const bool good = take(*matrix, colours);
    {
        Locked lock;
        ++gNightCalls;
        if (good) gNightSent = colours, gNightNew = true;
        else ++gNightRefused;
    }
    if (good) (void)thread_call_enter(gNightCall);
    return gNight >= 2 && gWhiteOk;
}

// The panel is to be dark or lit (BaldurScreen.cpp, which has switched the light off by then). true: it shows pictures, the light may go on. false: it wakes
// up first and says so, baldur_screen_shows().
extern "C" bool baldur_panel_lit(bool on)
{
    if (!gLock) return true;
    bool asleep;
    {
        Locked lock;
        if (!on && !gDark) gDarkSince = mach_absolute_time();
        gDark = !on;
        if (on) gTriesDown = 0;
        asleep = gAsleep;
    }
    if (on && asleep) thread_wakeup(&gLastUse);
    return !asleep;
}

// Whether the display's supply may go off: its own domain is down already and everything the controller was set to is kept (PanelDomain.h). For the last core of a sleep
// (BaldurSleep.cpp), when nobody else runs.
extern "C" bool baldur_panel_saved(void) { return gSleep.depth == kDomain && gSleep.power().isOff; }

// How deep the panel sleeps while it is dark, asked or told (debug.baldur_panelsleep, GopDisplaySupport.cpp). false: it cannot.
extern "C" bool baldur_panel_depth(uint32_t *depth, bool tell)
{
    if (tell && (!gHardware.word || *depth > kDeepest)) return false;
    if (tell) {
        __atomic_store_n(&gDepth, *depth, __ATOMIC_RELEASE);
        gTriesDown = 0;
        thread_wakeup(&gLastUse);
    } else *depth = __atomic_load_n(&gDepth, __ATOMIC_ACQUIRE);
    return true;
}

// Whether the glass starts from its reset when it wakes up, asked or told (debug.baldur_panel_start, GopDisplaySupport.cpp).
extern "C" uint32_t baldur_panel_anew(const uint32_t *tell)
{
    if (tell) __atomic_store_n(&gAnew, *tell, __ATOMIC_RELEASE);
    return __atomic_load_n(&gAnew, __ATOMIC_ACQUIRE);
}

// Somebody else needs the display controller, for a monitor (package/BaldurDp): when this returns, its clock runs, and it does until it is given back.
extern "C" void baldur_controller_use(bool on)
{
    if (on) __atomic_fetch_add(&gMonitors, 1u, __ATOMIC_ACQ_REL);
    else __atomic_fetch_sub(&gMonitors, 1u, __ATOMIC_ACQ_REL);
    if (!gLock || !on) return;
    for (uint32_t i = 0; i < 300 && gAsleep && (!gSleep.depth || gSleep.depth > kLinks); ++i) {
        thread_wakeup(&gLastUse);
        IOSleep(5);
    }
}

// Something moves or is about to: the full rate again.
extern "C" void baldur_scan_wake(void)
{
    if (!gLock) return;
    __atomic_store_n(&gLastUse, mach_absolute_time(), __ATOMIC_RELEASE);
    if (__atomic_load_n(&gLevel, __ATOMIC_ACQUIRE)) thread_wakeup(&gLastUse);
}

// How long a still screen takes to answer a finger: from the touch being told to macOS to the first new picture going to the panel. kind: 1
// with the GPU raised beforehand, 0 without (baldur-boost=2 takes turns). Only times are kept.
static uint64_t gTouchedAt, gHandedLast;
static uint32_t gTouchKind;
static struct {uint32_t count, sumUs, mostUs, told;} gAnswer[2];
extern "C" void baldur_scan_touched(uint32_t kind)
{
    const uint64_t now = mach_absolute_time();
    if (!gFlips || __atomic_load_n(&gTouchedAt, __ATOMIC_ACQUIRE) || now - __atomic_load_n(&gHandedLast, __ATOMIC_ACQUIRE) < ticks(150000000)) return;
    __atomic_store_n(&gTouchKind, kind & 1, __ATOMIC_RELAXED);
    __atomic_store_n(&gTouchedAt, now, __ATOMIC_RELEASE);
}
static void answered()
{
    const uint64_t now = mach_absolute_time(), at = __atomic_exchange_n(&gTouchedAt, 0, __ATOMIC_ACQ_REL);
    __atomic_store_n(&gHandedLast, now, __ATOMIC_RELEASE);
    if (!at) return;
    const uint32_t us = uint32_t(nanoseconds(now - at) / 1000), kind = __atomic_load_n(&gTouchKind, __ATOMIC_RELAXED);
    auto &a = gAnswer[kind];
    if (us > 100000) return;                                        // the finger changed nothing: a picture of something else
    a.sumUs += us;
    if (us > a.mostUs) a.mostUs = us;
    if (++a.count < 10) return;
    if (a.told++ < 12) IOLog("BALDUR Panel: a still screen answers a finger after %u us, at most %u (10 touches, GPU %s)\n", a.sumUs / a.count, a.mostUs, kind ? "raised" : "not raised");
    a.count = a.sumUs = a.mostUs = 0;
}

// The buffer to draw the next frame into; nullptr: the boot loader's.
extern "C" void *baldur_scan_begin(void)
{
    baldur_scan_wake();
    if (!gFlips) return nullptr;
    bool stuck;
    {
        Locked lock;
        gRotation.settle(taken());
        stuck = gRotation.next != Rotation::kNone && mach_absolute_time() - gHanded > gStuckAfter;
    }
    // Test 28 gave the buffers up here for one look at a bad moment. The controller gets six slow refreshes to prove that it still listens.
    for (uint32_t i = 0; stuck && i < 200; ++i) {
        IOSleep(1);
        Locked lock;
        gRotation.settle(taken());
        stuck = gRotation.next != Rotation::kNone;
    }
    if (stuck) {
        IOLog("BALDUR Panel: the controller takes no address any more (flush %#x), one buffer from now on\n", get(gFlushAt));
        Locked lock;
        gFlips = false;
        show(gBase);
        return nullptr;
    }
    // The third one belongs to the GPU, which is late: the newer of the others is shown at the next refresh, then the older is free.
    for (uint32_t i = 0; i < 30; ++i) {
        {
            Locked lock;
            gRotation.settle(taken());
            if (!gRotation.full()) break;
        }
        IOSleep(1);
    }
    Locked lock;
    gDrawing = gRotation.spare();
    return gBuffer[gDrawing];
}

// In place of baldur_scan_end: the GPU has not finished with the buffer of baldur_scan_begin. false: now it has.
extern "C" void baldur_scan_hold(bool on)
{
    if (on && gDrawing == Rotation::kNone) return;
    Locked lock;
    gRotation.held = on ? gDrawing : Rotation::kNone;
    if (on) gDrawing = Rotation::kNone;
}

// Where that buffer is in memory, for the GPU; 0: only the boot loader's.
extern "C" uint32_t baldur_scan_address(void)
{
    return gFlips && gDrawing != Rotation::kNone ? gPhysical[gDrawing] : 0;
}

extern "C" void baldur_scan_wait(void)
{
    for (uint32_t i = 0; gFlips && i < 60; ++i) {
        if (taken()) return;
        IOSleep(1);
    }
}

// The frame is complete: shown from the next refresh on.
extern "C" void baldur_scan_end(bool drawn)
{
    if (!gFlips || gDrawing == Rotation::kNone) return;
    const uint32_t buffer = gDrawing;
    gDrawing = Rotation::kNone;
    if (!drawn) return;
    answered();
    Locked lock;
    clearOfRefresh();
    gRotation.hand(buffer, taken());
    show(gPhysical[buffer]);
    gHanded = mach_absolute_time();
    ++gFlipped;
}

// The newest complete picture, for screenshots; nullptr: the boot loader's buffer has it.
extern "C" const volatile void *baldur_scan_picture(void)
{
    if (!gFlips) return nullptr;
    Locked lock;
    return gBuffer[gRotation.next != Rotation::kNone ? gRotation.next : gRotation.shown];
}

// Back to the buffer the text console draws into, for a panic. No lock: whoever holds it may never come back.
extern "C" void baldur_scan_console(void)
{
    if (!gFlips || gAsleep) return;
    gFlips = false;
    show(gBase);
}

// The rate macOS is told (NativeLegacyDisplay.cpp). Without the panel's own: the boot argument vsync.
extern "C" unsigned native_legacy_refresh_hz(void)
{
    if (const uint32_t hz = __atomic_load_n(&gHz, __ATOMIC_ACQUIRE); gCounting && hz) return hz;
    unsigned hz = 0;
    PE_parse_boot_argn("vsync", &hz, sizeof hz);
    return hz;
}

// The panel's refreshes as NativeLegacyDisplay.cpp takes them from a display controller driver.
extern "C" int sheng_dpu_vblank_register(void (*callback)(void *), void *context)
{
    if (!gTick || gCallback) return -1;
    gContext = context;
    gCallback = callback;
    return 0;
}

extern "C" void sheng_dpu_vblank_arm(bool on)
{
    if (!gTick) return;
    const bool before = __atomic_exchange_n(&gArmed, on, __ATOMIC_ACQ_REL);
    if (!on || before) return;
    baldur_scan_wake();
    uint32_t at, lines;
    {
        Locked lock;
        at = line();
        lines = gLines;
    }
    nextTick(mach_absolute_time() + ticks(lineTime(at < lines ? lines - at : 0)));
}

extern "C" uint64_t sheng_dpu_vblank_last_abs(void) { return __atomic_load_n(&gRefresh, __ATOMIC_ACQUIRE); }

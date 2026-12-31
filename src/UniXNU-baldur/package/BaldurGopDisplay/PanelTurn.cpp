// SPDX-License-Identifier: BSD-2-Clause-Patent
// The landscape display on the upright panel: the boot argument, the threads that turn a frame, the buffer for frames that need drawing
// before they can be turned (scaled, letterboxed or half-float ones). See PanelTurn.h.
// Two ways to do less of it, both off unless asked for, both falling back to the plain copy of a picture whenever something is not as expected:
// baldur-turn-diff=1: only the tiles that differ from what the buffer holds are turned and written (PanelTiles.h).
// baldur-gpu-turn=1: the GPU turns the picture (BaldurGpuTurn.inc in the GPU driver) while the display's thread sleeps.
// baldur-gpu-turn=2: the GPU is told to as soon as macOS hands the picture over, behind the work that draws it; nobody waits in between.
//                    5 and 6: the same, the GPU asks the processors' caches for the picture as well as the memory.
// baldur-turn-async=1: a thread of its own turns the picture. Without it the turn, 1.5 to 2.5 ms, happens inside the display's work loop, mostly on
//                      WindowServer's own thread in the middle of IOMobileFramebufferSwapEnd: a third of the time that thread has for a picture at
//                      165 Hz, and macOS's frame clock waits for the same work loop. 2: every other 512 pictures, to compare (/dev/baldurpace).
// The picture lifted above the on-screen keyboard (/dev/baldurlift, PanelLiftNode.cpp): two parts instead of one, PanelLift.h, docs/baldur-keyboard.md.
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/thread.h>
#include <libkern/c++/OSObject.h>
#include <pexpert/pexpert.h>
#include "PanelLift.h"
#include "PanelPace.h"
#include "PanelTiles.h"

extern "C" void flush_dcache64(uint64_t addr, unsigned count, int phys);
extern "C" void *baldur_scan_begin(void);         // PanelScan.cpp: a buffer that is not being shown; nullptr: only the one
extern "C" void baldur_scan_end(bool drawn);
extern "C" const volatile void *baldur_scan_picture(void);
extern "C" void baldur_scan_wait(void);              // until the last buffer handed over is being shown
extern "C" uint32_t baldur_scan_address(void);       // where the buffer of baldur_scan_begin is in memory
extern "C" void baldur_scan_hold(bool on);           // instead of baldur_scan_end: the GPU still has that buffer; false: no more
extern "C" unsigned native_legacy_refresh_hz(void);
extern "C" bool baldur_screen_lit(void) __attribute__((weak_import));
// BaldurLab.cpp. stale: the GPU drew the picture and no processor has read it from memory yet.
extern "C" void baldur_lab_film(const void *picture, uint64_t stride, uint32_t width, uint32_t height, bool stale) __attribute__((weak_import));
extern "C" uint32_t baldur_panel_turn(void);
extern "C" uint32_t baldur_panel_large(void);
extern "C" uint32_t baldur_panel_desktop(void);      // PanelHold.cpp: how macOS itself has turned its picture
extern "C" void baldur_lift_offer(uint32_t width, uint32_t height);       // PanelLiftNode.cpp: there are pictures now, of this size
// BaldurGpuTurn.inc. submit: 0 given to the GPU, > 0 not now, < 0 never again. state and wait: 1 done, 0 not yet, -1 lost.
extern "C" int baldur_gputurn_submit(void *memory, uint64_t offset, uint64_t stride, uint32_t width, uint32_t height, uint32_t turn, uint64_t panel,
                                     uint32_t panelStride, uint32_t panelOffset, uint32_t flags) __attribute__((weak_import));
extern "C" int baldur_gputurn_state(uint32_t *drawUs, uint32_t *allUs) __attribute__((weak_import));
extern "C" int baldur_gputurn_wait(uint32_t us) __attribute__((weak_import));
extern "C" void baldur_panel_turn_request(uint32_t turn, bool fromSensor);

namespace {

constexpr unsigned kHelpers = 3;   // besides the display's own thread

IOLock *gLock;
IOLock *gFrame;             // one picture at a time: a frame of macOS's or the shown one turned over
uint32_t gTurn = 1;         // 1: not read yet
bool gBySensor = true;
uint32_t gSensed;           // how the tablet is held, also while that is not followed
uint64_t gPanelStride, gPanelBytes;     // gFrame: of the last frame
baldur_turn::Job gJob;
baldur_turn::Spin gSpin;
bool gSpins;                // gLock: the bands are gSpin's, not gJob's
bool gStale;                // gLock: the picture was drawn by the GPU, what the caches hold of it is old
uint32_t gRound, gBands;    // gLock
uint64_t gNext;             // round << 32 | next band
uint32_t gDone;
unsigned gThreads;
void *gCanvas;
uint64_t gCanvasBytes;

// baldur-turn-diff. gFrame, but gKnown and gWritten while the bands are drawn.
baldur_turn::Buffers gTiles;
uint64_t *gSignatures[baldur_turn::Buffers::kCount];
uint32_t gSignatureCount, gCompare = 2;     // 2: not read yet
uint64_t *gKnown;                           // gLock: of the buffer that is drawn now; nullptr: draw all of it
uint32_t gWritten;
uint32_t gWrong;                            // pictures that did not show what the signatures said

// baldur-gpu-turn. gFrame, but gAhead: the display's work loop only.
struct Ahead {                              // the picture macOS has handed over and that may still be drawn by the GPU
    const void *request;
    uint64_t swapped;
    void *memory;
    uint64_t offset, stride;
    uint32_t width, height;
    bool gpuDrawn;
} gAhead;
struct {bool pending, late; uint32_t turn, width, height; uint64_t stride; uint8_t *panel; baldur_lift::View view;} gByGpu;     // late: it may still write to the buffer
uint32_t gGpuMode = ~0u, gGpuPictures, gGpuLate;
bool gGpuOff, gGpuOther;                     // gGpuOther: the 2D engine counts its quarter turns the other way round than Mesa's names say
constexpr uint32_t kGpuWaitUs = 12000, kGpuLateMost = 3;

// baldur-turn-async. gLaterLock.
struct Later {
    baldur_turn_ended ended;
    OSObject *display, *from, *to;          // held until the picture is turned
    const void *request;
    volatile void *panel;
    uint64_t panelBytes, panelStride;
    const void *picture;
    uint64_t pictureBytes, pictureStride;
    uint32_t width, height;
} gLater;
IOLock *gLaterLock;
bool gLaterGiven, gLaterBusy;
uint32_t gAsync = ~0u, gAsyncTurns;         // ~0: not read yet
bool gApart;                                // gFrame: this picture is that thread's

// What is told now and then.
struct Spread {
    uint32_t count, most;
    uint64_t sum;
    void add(uint32_t us) { ++count, sum += us, most = us > most ? us : most; }
    uint32_t mean() const { return count ? uint32_t(sum / count) : 0; }
};
struct {
    uint32_t pictures, busy, late1, late2, named, lines;
    Spread cpu, draw, all, swap;
    uint64_t compared, written, told;
} gCount;

uint32_t microseconds(uint64_t from, uint64_t to)
{
    uint64_t ns = 0;
    if (to > from) absolutetime_to_nanoseconds(to - from, &ns);
    return ns / 1000 > 0xffffffff ? 0xffffffff : uint32_t(ns / 1000);
}

void finished(uint32_t count)
{
    __asm__ volatile("dsb sy" ::: "memory");   // this processor's panel writes are out before the frame counts as shown
    if (__atomic_add_fetch(&gDone, 1u, __ATOMIC_ACQ_REL) == count) {
        IOLockLock(gLock);
        IOLockWakeup(gLock, &gDone, true);
        IOLockUnlock(gLock);
    }
}

// Draws bands of the given round until none is left. Whoever finishes the last one wakes the display's thread.
void draw(const baldur_turn::Job &job, const baldur_turn::Spin *spin, bool stale, uint64_t *known, uint32_t round, uint32_t count)
{
    for (;;) {
        uint64_t next = __atomic_load_n(&gNext, __ATOMIC_ACQUIRE);
        if (uint32_t(next >> 32) != round || uint32_t(next) >= count) return;
        if (!__atomic_compare_exchange_n(&gNext, &next, next + 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) continue;
        if (spin) {
            baldur_turn::spinBand(*spin, uint32_t(next));
            finished(count);
            continue;
        }
        const uint32_t size = baldur_turn::bandRows(job), beside = job.large ? baldur_turn::kBeside : 0;
        const uint32_t start = uint32_t(next) * size, y = start > beside ? start - beside : 0;
        const uint32_t end = job.height - start > size + beside ? start + size + beside : job.height;
        if (stale) flush_dcache64(reinterpret_cast<uint64_t>(job.picture + uint64_t(y) * job.pictureStride), unsigned((end - y) * job.pictureStride), 0);
        if (job.large) baldur_turn::largeBand(job, uint32_t(next));
        else if (known) __atomic_add_fetch(&gWritten, baldur_turn::tileBand(job, uint32_t(next), known), __ATOMIC_RELAXED);
        else baldur_turn::band(job, uint32_t(next));
        finished(count);
    }
}

void helper(void *, wait_result_t)
{
    uint32_t seen = 0;
    IOLockLock(gLock);
    for (;;) {
        while (gRound == seen) IOLockSleep(gLock, &gRound, THREAD_UNINT);
        seen = gRound;
        const baldur_turn::Job job = gJob;
        const uint32_t count = gBands;
        const bool stale = gStale, spins = gSpins;
        const baldur_turn::Spin spin = gSpin;
        uint64_t *const known = gKnown;
        IOLockUnlock(gLock);
        draw(job, spins ? &spin : nullptr, stale, known, seen, count);
        IOLockLock(gLock);
    }
}

// One picture by all threads. gFrame is held.
void share(const baldur_turn::Job &job, const baldur_turn::Spin *spin, bool stale, uint32_t count, uint64_t *known = nullptr)
{
    IOLockLock(gLock);
    gJob = job;
    gSpins = spin != nullptr;
    if (spin) gSpin = *spin;
    gBands = count;
    gStale = stale;
    gKnown = known;
    __atomic_store_n(&gWritten, 0u, __ATOMIC_RELAXED);
    const uint32_t round = ++gRound;
    __atomic_store_n(&gDone, 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&gNext, uint64_t(round) << 32, __ATOMIC_RELEASE);
    if (gThreads) IOLockWakeup(gLock, &gRound, false);
    IOLockUnlock(gLock);
    draw(job, spin, stale, known, round, count);
    IOLockLock(gLock);
    while (__atomic_load_n(&gDone, __ATOMIC_ACQUIRE) < count) IOLockSleep(gLock, &gDone, THREAD_UNINT);
    IOLockUnlock(gLock);
}

// ---- lifted above the keyboard ------------------------------------------------------------------------------------------------------
// gFrame, but gZone. Nothing in here happens until a keyboard has opened /dev/baldurlift.

struct {
    bool used, stuck;                       // stuck: there is no picture to draw again, macOS's next one brings what is wanted
    const uint8_t *layer;                   // the keyboard, `rows` rows of `width` pixels; nullptr: none
    uint32_t width, height, rows;           // width, height: of the picture it is made for
    baldur_lift::Motion motion;
    baldur_lift::Bands bands;
    baldur_lift::Buffers buffers;
    baldur_lift::View shown;                // in the buffer handed over last
    bool counting;
    uint32_t pictures, told;
    uint64_t began, before, longest;        // ns, for the line in the log
} gLift;
uint32_t gZone;                             // baldur_lift::packed, for the fingers
struct {                                    // the picture shown last: macOS's surface, held, or our own canvas; neither: not in memory any more
    IOMemoryDescriptor *memory;
    const uint8_t *canvas;
    uint64_t offset, stride;
    uint32_t width, height;
} gLast;
struct {IOMemoryDescriptor *memory; IOMemoryMap *map;} gSeen[3];                                 // mapped while the picture moves
uint32_t gWidth, gHeight;                   // of the last picture

uint64_t nowNs()
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns;
}

// Where a picture of this size goes now.
baldur_lift::View liftFor(uint32_t width, uint32_t height)
{
    if (!gLift.used || !gLift.layer || width != gLift.width || height != gLift.height || baldur_panel_desktop() || baldur_panel_large()) return {0, 0};
    return gLift.motion.at(nowNs());
}

void tellZone()
{
    const uint32_t keys = !gLift.layer || (gLift.stuck && !gLift.shown.keys) ? 0 : gLift.motion.to.keys;
    __atomic_store_n(&gZone, baldur_lift::packed({keys, gLift.shown.shift}), __ATOMIC_RELEASE);
}

// The keyboard's part of a buffer: only what has changed since that buffer was drawn last. all: the whole picture onto the whole panel.
void drawKeys(const baldur_turn::Job &all, baldur_lift::View v)
{
    if (!gLift.used) return;
    const baldur_lift::Buffers::Rows r = gLift.buffers.draw(all.panel, all.turn, v.keys, gLift.bands);
    if (r.first >= r.end) return;
    const baldur_turn::Job j = baldur_lift::keysJob(all, v, gLift.layer, uint64_t(gLift.width) * 4, r.first, r.end);
    share(j, nullptr, false, baldur_turn::bands(j));
}

void lastForget()
{
    if (gLast.memory) gLast.memory->release();
    gLast = {};
}

// A buffer goes to the panel. memory: where its picture is, nullptr: nowhere that lasts.
void handed(const baldur_turn::Job &all, baldur_lift::View v, void *memory, uint64_t offset)
{
    gWidth = all.width, gHeight = all.height;
    if (!all.large) baldur_lift_offer(all.width, all.height);
    if (!gLift.used) return;
    auto *m = memory ? OSDynamicCast(IOMemoryDescriptor, static_cast<OSObject *>(memory)) : nullptr;
    if (!m || m != gLast.memory) {
        if (m) m->retain();
        lastForget();
    }
    if (m) gLast = {m, nullptr, offset, all.pictureStride, all.width, all.height};
    else if (all.picture == gCanvas && !all.large) gLast = {nullptr, all.picture, 0, all.pictureStride, all.width, all.height};
    if (gLift.counting) {
        const uint64_t now = nowNs();
        if (gLift.pictures++ && now - gLift.before > gLift.longest) gLift.longest = now - gLift.before;
        gLift.before = now;
    }
    gLift.shown = v;
    gLift.stuck = false;
    tellZone();
    if (gLift.motion.moving || v != liftFor(all.width, all.height)) IOLockWakeup(gFrame, &gLift, true);
}

void unseen()
{
    for (auto &s : gSeen) {
        if (!s.memory) continue;
        s.map->release();
        (void)s.memory->complete();
        s.memory->release();
        s = {};
    }
}

const uint8_t *seen()                       // the last picture's first pixel; nullptr: it cannot be had
{
    if (!gLast.memory) return gLast.canvas;     // may be drawn into meanwhile: then the new one follows at once
    const uint64_t end = gLast.offset + gLast.stride * gLast.height;
    for (auto &s : gSeen)
        if (s.memory == gLast.memory) return s.map->getLength() >= end ? reinterpret_cast<const uint8_t *>(s.map->getVirtualAddress()) + gLast.offset : nullptr;
    unsigned at = 0;
    while (at < 3 && gSeen[at].memory) ++at;
    if (at == 3) unseen(), at = 0;
    if (gLast.memory->prepare() != kIOReturnSuccess) return nullptr;
    IOMemoryMap *map = gLast.memory->map(kIOMapAnywhere | kIOMapReadOnly | kIOMapCopybackCache);
    if (!map || !map->getVirtualAddress() || map->getLength() < end) {
        if (map) map->release();
        (void)gLast.memory->complete();
        return nullptr;
    }
    gLast.memory->retain();
    gSeen[at] = {gLast.memory, map};
    return reinterpret_cast<const uint8_t *>(map->getVirtualAddress()) + gLast.offset;
}

void gpuIsDone();
void gpuDrop();

// macOS's last picture once more, at another place: it draws nothing new for a keyboard it does not know of. False: not possible.
bool again(baldur_lift::View v)
{
    const uint8_t *picture = gPanelStride && gLock ? seen() : nullptr;
    if (!picture) return false;
    gpuIsDone();
    gpuDrop();
    auto *to = static_cast<uint8_t *>(baldur_scan_begin());
    const baldur_turn::Job all = {picture, gLast.stride, to, gPanelStride, gLast.width, gLast.height, baldur_panel_turn(), false};
    if (!to || !baldur_turn::valid(all, gLast.stride * gLast.height, gPanelBytes)) {
        baldur_scan_end(false);
        return false;
    }
    gTiles.forget(to);
    const baldur_turn::Job upper = baldur_lift::pictureJob(all, v);
    share(upper, nullptr, true, baldur_turn::bands(upper));
    drawKeys(all, v);
    baldur_scan_end(true);
    handed(all, v, gLast.memory, gLast.offset);
    baldur_pace_picture(0, mach_absolute_time(), true);
    return true;
}

// Moves the picture while macOS has nothing new to show. macOS's own pictures take their place in between, each where the way has got to by then.
void glide(void *, wait_result_t)
{
    uint32_t waited = 0;
    IOLockLock(gFrame);
    for (;;) {
        const bool there = gLift.motion.over(nowNs());
        if (there) gLift.motion.finish();
        const baldur_lift::View v = liftFor(gLift.width, gLift.height);
        const bool right = v == gLift.shown;
        if (!gLift.used || gLift.stuck || (right && there)) {
            if (right && gLift.counting) {
                gLift.counting = false;
                if (gLift.pictures && gLift.told++ < 20)
                    IOLog("BALDUR Lift: %u rows up, the keyboard has %u: %u pictures in %llu ms, at most %llu ms apart\n", v.shift, v.keys, gLift.pictures,
                          (gLift.before - gLift.began) / 1000000, (gLift.longest + 500000) / 1000000);
            }
            waited = 0;
            unseen();
            IOLockSleep(gFrame, &gLift, THREAD_UNINT);
            continue;
        }
        bool drawn = false;
        if (!right && gByGpu.pending && ++waited < 25) {}           // one of macOS's from before is with the GPU: first that, then this
        else if (!right) {
            waited = 0;
            drawn = again(v);
            if (!drawn) gLift.motion.finish(), gLift.stuck = true, tellZone();
        }
        IOLockUnlock(gFrame);
        if (drawn) baldur_scan_wait();
        else IOSleep(2);
        IOLockLock(gFrame);
    }
}

// ---- by the GPU ---------------------------------------------------------------------------------------------------------------------

uint32_t gpuMode()                          // 0: not at all; see the top
{
    if (gGpuMode == ~0u) {
        uint32_t value = 0;
        (void)PE_parse_boot_argn("baldur-gpu-turn", &value, sizeof(value));
        gGpuMode = value <= 6 && (value & 3) && (value & 3) != 3 ? value : 0;
        if (value && !gGpuMode) IOLog("BALDUR Turn: baldur-gpu-turn=%u is not known, the processors turn the pictures\n", value);
    }
    return gGpuOff || !baldur_gputurn_submit || !baldur_gputurn_state || !baldur_gputurn_wait ? 0 : gGpuMode;
}

void gpuOff(const char *why)
{
    if (!gGpuOff) IOLog("BALDUR Turn: %s, the processors turn the pictures from now on\n", why);
    gGpuOff = true;
}

// The buffer is kept out of the rotation until the GPU is done with it: a picture that comes late must not come on top of a newer one.
void gpuWasLate(const char *what)
{
    ++gGpuLate;
    gByGpu.late = true;
    gLift.buffers.forget(gByGpu.panel);
    baldur_scan_hold(true);
    IOLog("BALDUR Turn: the GPU had not turned a picture in time (%s, %u of %u)\n", what, gGpuLate, kGpuLateMost);
    if (gGpuLate >= kGpuLateMost) gpuOff("the GPU is too late");
}

void gpuIsDone()
{
    if (!gByGpu.late || baldur_gputurn_state(nullptr, nullptr) == 0) return;
    gByGpu.late = false;
    baldur_scan_hold(false);
}

// Lets the picture gAhead be turned into the free buffer. The first one is always the processors': it tells how the panel's memory is laid out.
bool gpuStart()
{
    gpuIsDone();
    const uint32_t mode = gpuMode();
    if (gLift.used && !gLift.motion.over(nowNs())) return false;            // steps finer than the engine can take
    if (!mode || !gAhead.gpuDrawn || !gAhead.memory || !gPanelStride || baldur_panel_large() || baldur_gputurn_state(nullptr, nullptr) == 0) return false;
    auto *to = static_cast<uint8_t *>(baldur_scan_begin());
    const uint32_t address = to ? baldur_scan_address() : 0, turn = baldur_panel_turn();
    if (!address || gPanelBytes / gPanelStride != gAhead.width || gPanelStride < uint64_t(gAhead.height) * 4) {
        baldur_scan_end(false);
        return false;
    }
    const baldur_lift::View v = liftFor(gAhead.width, gAhead.height);
    const int given = baldur_gputurn_submit(gAhead.memory, gAhead.offset + v.shift * gAhead.stride, gAhead.stride, gAhead.width, gAhead.height - v.keys,
                                              gGpuOther ? 360 - turn : turn, address, uint32_t(gPanelStride), turn == 270 ? v.keys * 4 : 0, mode >> 2);
    if (given) {
        baldur_scan_end(false);
        if (given < 0) gpuOff("the GPU does not take the picture");
        else ++gCount.busy;
        return false;
    }
    gByGpu = {true, false, turn, gAhead.width, gAhead.height, gAhead.stride, to, v};
    return true;
}

// Something else is to be drawn: the picture the GPU has is finished first, so that it does not come on top, and then forgotten.
void gpuDrop()
{
    if (!gByGpu.pending) return;
    gByGpu.pending = false;
    gTiles.forget(gByGpu.panel);
    gLift.buffers.forget(gByGpu.panel);
    if (baldur_gputurn_wait(4 * kGpuWaitUs) == 0) gpuWasLate("a picture nobody wanted any more");
    else baldur_scan_end(false);
}

// Whether the picture is on the panel's buffer now, drawn by the GPU. all.panel is set to that buffer. If not, the processors draw it.
bool gpuFinish(baldur_turn::Job &all)
{
    const baldur_lift::View v = gByGpu.view;
    const bool same = all.turn == gByGpu.turn && all.width == gByGpu.width && all.height == gByGpu.height && all.pictureStride == gByGpu.stride &&
                      (!v.keys || (gLift.layer && gLift.rows >= v.keys && gLift.width == all.width && gLift.height == all.height));
    gByGpu.pending = false;
    all.panel = gByGpu.panel;
    const baldur_turn::Job job = baldur_lift::pictureJob(all, v);
    gTiles.forget(gByGpu.panel);
    uint32_t drawUs = 0, allUs = 0;
    const int state = baldur_gputurn_wait(kGpuWaitUs);
    if (state < 0) gpuOff("the GPU lost a picture");
    if (state == 0) gpuWasLate("waiting for it");
    if (state != 1 || !same) return false;
    (void)baldur_gputurn_state(&drawUs, &allUs);
    // Is it what the processors would have drawn? All of the first pictures' samples, later a few of every 64th picture.
    const uint32_t samples = gGpuPictures < 16 ? 400 : gGpuPictures % 64 ? 0 : 24;
    baldur_turn::Difference bad = {};
    if (samples && !baldur_turn::shows(job, gGpuPictures, samples, bad, [](const void *at) { flush_dcache64(reinterpret_cast<uint64_t>(at), 4, 0); })) {
        IOLog("BALDUR Turn: GPU picture %u is wrong at %u,%u: %#x instead of %#x\n", gGpuPictures, bad.x, bad.y, bad.panel, bad.picture);
        // No processor has seen this engine turn anything on this tablet. The one mistake that can be told from all others is put right, once.
        baldur_turn::Job other = job;
        other.turn = 360 - job.turn;
        baldur_turn::Difference ignored = {};
        if (!gGpuOther && baldur_turn::shows(other, gGpuPictures, samples, ignored, [](const void *) {})) {
            gGpuOther = true;
            IOLog("BALDUR Turn: it is upside down: the GPU is told to turn the other way from now on\n");
        } else {
            gpuOff("the GPU turned a picture wrongly");
        }
        return false;
    }
    if (++gGpuPictures == 1) IOLog("BALDUR Turn: the GPU has turned its first picture: drawn in %u us, done %u us after it was given to it\n", drawUs, allUs);
    gCount.draw.add(drawUs);
    gCount.all.add(allUs);
    return true;
}

// ---- only what has changed ----------------------------------------------------------------------------------------------------------

bool comparing()
{
    if (gCompare == 2) {
        uint32_t value = 0;
        (void)PE_parse_boot_argn("baldur-turn-diff", &value, sizeof(value));
        gCompare = value == 1;
    }
    return gCompare == 1;
}

// The signatures of the buffer the job draws into; nullptr: draw all of it.
uint64_t *signatures(const baldur_turn::Job &job, uint32_t &buffer, bool &fresh)
{
    const uint32_t count = baldur_turn::tileCount(job), bytes = count * 8;
    if (gSignatureCount != count) {
        for (uint64_t *&s : gSignatures) {
            if (s) IOFreeAligned(s, vm_size_t(gSignatureCount) * 8);
            s = nullptr;
        }
        gTiles.forget();
        gSignatureCount = count;
        for (uint64_t *&s : gSignatures) s = static_cast<uint64_t *>(IOMallocAligned(bytes, 64));
    }
    for (uint64_t *s : gSignatures)
        if (!s) return nullptr;
    buffer = gTiles.begin(job, fresh);
    if (buffer >= baldur_turn::Buffers::kCount) return nullptr;
    if (fresh) __builtin_memset(gSignatures[buffer], 0, bytes);
    return gSignatures[buffer];
}

// A few places of every picture that was only partly written: does the buffer hold what it was said to hold?
bool compared(const baldur_turn::Job &job, uint32_t seed)
{
    baldur_turn::Difference bad = {};
    if (baldur_turn::shows(job, seed, 12, bad, [](const void *) {})) return true;
    if (++gWrong <= 8) IOLog("BALDUR Turn: the panel's buffer has changed by itself at %u,%u: %#x instead of %#x, drawn again\n", bad.x, bad.y, bad.panel, bad.picture);
    if (gWrong == 8) {
        gCompare = 0;
        IOLog("BALDUR Turn: too often, every picture is drawn completely from now on\n");
    }
    gTiles.forget();
    return false;
}

// ---- how it goes --------------------------------------------------------------------------------------------------------------------

void tell()
{
    const uint64_t now = mach_absolute_time();
    ++gCount.pictures;
    if (gAhead.swapped) {
        const uint32_t us = microseconds(gAhead.swapped, now), hz = native_legacy_refresh_hz(), period = 1000000 / (hz ? hz : 120);
        gCount.swap.add(us);
        if (us > period) ++gCount.late1;
        if (us > 2 * period) ++gCount.late2;
    }
    baldur_pace_picture(gAhead.swapped, now, gApart);
    if (!gCount.told) gCount.told = now;
    if (microseconds(gCount.told, now) < (gCount.lines < 12 ? 10000000u : 300000000u)) return;
    gCount.told = now;
    ++gCount.lines;
    const auto &c = gCount;
    IOLog("BALDUR Turn: %u pictures; from the swap to the panel %u us, at most %u; %u later than a refresh, %u later than two; changed part named %u times\n", c.pictures,
          c.swap.mean(), c.swap.most, c.late1, c.late2, c.named);
    IOLog("BALDUR Turn: processors %u of them, %u us, at most %u, %u%% of %llu tiles written; GPU %u, drawing %u us, at most %u, done after %u, at most %u, busy %u, late %u\n",
          c.cpu.count, c.cpu.mean(), c.cpu.most, c.compared ? uint32_t(c.written * 100 / c.compared) : 100, c.compared, c.all.count, c.draw.mean(), c.draw.most,
          c.all.mean(), c.all.most, c.busy, gGpuLate);
    const uint32_t lines = c.lines, named = c.named;
    gCount = {};
    gCount.lines = lines, gCount.named = named, gCount.told = now;
}

constexpr uint32_t kSpinMs = 420;

// What is shown turns round to the other way up. gFrame is held: macOS's next picture waits for the end. Returns the number of pictures.
uint32_t turnOver(uint32_t &milliseconds)
{
    const auto *shown = static_cast<const volatile uint8_t *>(baldur_scan_picture());
    const uint64_t rows = gPanelStride ? gPanelBytes / gPanelStride : 0, bytes = rows * gPanelStride;
    if (!shown || !bytes || !gThreads) return 0;
    // The panel's memory is slow to read: once into ordinary memory, already the other way up, which is the last picture.
    auto *old = static_cast<uint8_t *>(IOMallocAligned(vm_size_t(bytes), 16384));
    if (!old) return 0;
    baldur_turn::over(const_cast<const uint8_t *>(shown), old, bytes);
    uint32_t pictures = 0;
    uint64_t start = mach_absolute_time(), length, ns = 0;
    nanoseconds_to_absolutetime(uint64_t(kSpinMs) * 1000000, &length);
    const bool moving = !baldur_screen_lit || baldur_screen_lit();
    for (bool last = !moving; ; ) {
        auto *to = static_cast<uint8_t *>(baldur_scan_begin());
        if (!to) break;                                             // only the one buffer: macOS's next picture is the right way up
        const uint64_t gone = mach_absolute_time() - start;
        last = last || gone >= length;
        // old is upside down already, so the way goes from half a turn back to none: 1 - done turns the same way round.
        baldur_turn::Spin spin = baldur_turn::spinAt(old, to, gPanelStride, int32_t(gPanelStride / 4), int32_t(rows), last ? 0 : 1 - float(gone) / float(length));
        share(gJob, &spin, false, baldur_turn::spinBands(spin));
        baldur_scan_end(true);
        ++pictures;
        baldur_scan_wait();
        if (last) break;
    }
    absolutetime_to_nanoseconds(mach_absolute_time() - start, &ns);
    milliseconds = uint32_t(ns / 1000000);
    IOFreeAligned(old, vm_size_t(bytes));
    return pictures;
}

}  // namespace

// 90 (the default) or 270: a landscape display. 0: as the panel stands.
extern "C" uint32_t baldur_panel_turn(void)
{
    uint32_t value = __atomic_load_n(&gTurn, __ATOMIC_ACQUIRE);
    if (value == 1) {
        value = 90;
        (void)PE_parse_boot_argn("baldur-rotate", &value, sizeof(value));
        if (value != 270 && value != 0) value = 90;
        uint32_t unread = 1;
        if (!__atomic_compare_exchange_n(&gTurn, &unread, value, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) value = unread;
    }
    return value;
}

// The tablet is held the other way round: 90 or 270, 0 for "the other one". What is shown is turned over at once, because macOS draws nothing
// new for it: to macOS nothing has changed. Touches follow (BaldurTouch.cpp). Takes half a second.
extern "C" void baldur_panel_turn_request(uint32_t turn, bool fromSensor)
{
    const uint32_t now = baldur_panel_turn();
    if (fromSensor) __atomic_store_n(&gSensed, turn, __ATOMIC_SEQ_CST);
    if (!now || (fromSensor && !__atomic_load_n(&gBySensor, __ATOMIC_SEQ_CST))) return;
    if (!turn) turn = 360 - now;
    if ((turn != 90 && turn != 270) || !gFrame) return;
    IOLockLock(gFrame);
    if (turn != __atomic_load_n(&gTurn, __ATOMIC_ACQUIRE)) {
        gpuIsDone();
        gpuDrop();                          // it is the wrong way up now: the processors draw it when its turn comes
        __atomic_store_n(&gTurn, turn, __ATOMIC_RELEASE);
        uint32_t milliseconds = 0;
        const uint32_t pictures = turnOver(milliseconds);
        gTiles.forget();
        gLift.buffers.forget();
        IOLog("BALDUR GopDisplay: turned by %u now, %s, %u pictures in %u ms\n", turn, fromSensor ? "as the tablet is held" : "asked for", pictures, milliseconds);
    }
    IOLockUnlock(gFrame);
}

// Off: the direction is locked. On again: at once as the tablet is held now.
extern "C" void baldur_panel_turn_by_sensor(bool on)
{
    const bool before = __atomic_exchange_n(&gBySensor, on, __ATOMIC_SEQ_CST);
    const uint32_t sensed = __atomic_load_n(&gSensed, __ATOMIC_SEQ_CST);
    if (on && !before && sensed) baldur_panel_turn_request(sensed, true);
}

// 0 (the default): the panel's own pixels, the sharpest there is. baldur-large=1: macOS draws 2280 x 1428 and everything is a third larger on
// the panel, softer.
extern "C" uint32_t baldur_panel_large(void)
{
    static uint32_t large = 2;
    uint32_t value = __atomic_load_n(&large, __ATOMIC_RELAXED);
    if (value == 2) {
        value = 0;
        (void)PE_parse_boot_argn("baldur-large", &value, sizeof(value));
        value = value && baldur_panel_turn();
        __atomic_store_n(&large, value, __ATOMIC_RELAXED);
    }
    return value;
}

// Called on the display's work loop only.
extern "C" void *baldur_panel_canvas(uint64_t bytes)
{
    if (!bytes || bytes > (128ull << 20)) return nullptr;
    if (gCanvas && gCanvasBytes < bytes) {
        if (gFrame) IOLockLock(gFrame);
        if (gLast.canvas) lastForget();
        IOFreeAligned(gCanvas, vm_size_t(gCanvasBytes));
        gCanvas = nullptr;
        if (gFrame) IOLockUnlock(gFrame);
    }
    if (!gCanvas) {
        gCanvas = IOMallocAligned(vm_size_t(bytes), 16384);
        gCanvasBytes = gCanvas ? bytes : 0;
    }
    return gCanvas;
}

namespace {

bool turnCopy(volatile void *panel, uint64_t panelBytes, uint64_t panelStride, const void *picture, uint64_t pictureBytes, uint64_t pictureStride,
              uint32_t width, uint32_t height, bool stale)
{
    baldur_turn::Job job = {static_cast<const uint8_t *>(picture), pictureStride, static_cast<uint8_t *>(const_cast<void *>(panel)), panelStride, width, height,
                            baldur_panel_turn(), baldur_panel_large() != 0};
    struct Handled {~Handled() { gAhead = {}; }} handled;   // whatever comes of it, the next picture is another one
    gpuIsDone();
    if (!stale) gpuDrop(), gAhead = {};     // drawn by the processors first: the GPU cannot have this one
    void *const lasts = gAhead.stride == pictureStride && gAhead.width == width && gAhead.height == height ? gAhead.memory : nullptr;
    if (baldur_turn::valid(job, pictureBytes, panelBytes) && stale && (gByGpu.pending || ((gpuMode() & 3) == 1 && gpuStart()))) {
        if (gpuFinish(job)) {
            drawKeys(job, gByGpu.view);
            baldur_scan_end(true);
            handed(job, gByGpu.view, lasts, gAhead.offset);
            tell();
            if (&baldur_lab_film) baldur_lab_film(picture, pictureStride, width, height, true);     // behind tell(): the picture's time is not the film's
            return true;
        }
        gLift.buffers.forget(gByGpu.panel);
        baldur_scan_end(false);
    }
    void *spare = baldur_scan_begin();
    job.panel = static_cast<uint8_t *>(spare ? spare : const_cast<void *>(panel));
    if (!baldur_turn::valid(job, pictureBytes, panelBytes)) {
        baldur_scan_end(false);
        return false;
    }
    if (!gLock) {
        gLock = IOLockAlloc();
        if (!gLock) {
            baldur_scan_end(false);
            return false;
        }
        for (unsigned i = 0; i < kHelpers; ++i) {
            thread_t thread = nullptr;
            if (kernel_thread_start(helper, nullptr, &thread) != KERN_SUCCESS) continue;
            thread_deallocate(thread);
            ++gThreads;
        }
        IOLog("BALDUR GopDisplay: landscape %ux%u, turned by %u%s for the panel, %u helper threads\n", width, height, job.turn,
              job.large ? " and enlarged by a third" : "", gThreads);
    }
    gPanelStride = panelStride;
    gPanelBytes = panelStride * baldur_turn::onPanel(width, job.large);
    const uint64_t start = mach_absolute_time();
    uint32_t buffer = baldur_turn::Buffers::kCount;
    bool fresh = false;
    const baldur_lift::View v = liftFor(width, height);
    const baldur_turn::Job upper = baldur_lift::pictureJob(job, v);
    if (v.keys) gTiles.forget(job.panel);
    uint64_t *known = spare && !job.large && !v.keys && comparing() ? signatures(job, buffer, fresh) : nullptr;
    share(upper, nullptr, stale, baldur_turn::bands(upper), known);
    drawKeys(job, v);
    if (known) {
        const uint32_t written = __atomic_load_n(&gWritten, __ATOMIC_RELAXED), tiles = baldur_turn::tileCount(job);
        gCount.compared += tiles;
        gCount.written += written;
        if (fresh || compared(job, gCount.pictures)) gTiles.end(buffer, fresh, written, tiles);
        else share(job, nullptr, false, baldur_turn::bands(job));
    }
    gCount.cpu.add(microseconds(start, mach_absolute_time()));
    baldur_scan_end(true);
    handed(job, v, lasts, gAhead.offset);
    if (&baldur_lab_film) baldur_lab_film(picture, pictureStride, width, height, false);
    tell();
    return true;
}

}  // namespace

// Called on the display's work loop only: one frame at a time.
extern "C" bool baldur_panel_turn_copy(volatile void *panel, uint64_t panelBytes, uint64_t panelStride, const void *picture,
                                       uint64_t pictureBytes, uint64_t pictureStride, uint32_t width, uint32_t height, bool stale)
{
    if (!gFrame) gFrame = IOLockAlloc();
    if (!gFrame) return false;
    IOLockLock(gFrame);
    const bool drawn = turnCopy(panel, panelBytes, panelStride, picture, pictureBytes, pictureStride, width, height, stale);
    IOLockUnlock(gFrame);
    return drawn;
}

namespace {

void apart(void *, wait_result_t)
{
    for (;;) {
        IOLockLock(gLaterLock);
        while (!gLaterGiven) IOLockSleep(gLaterLock, &gLaterGiven, THREAD_UNINT);
        const Later job = gLater;
        gLaterGiven = false;
        gLaterBusy = true;
        IOLockUnlock(gLaterLock);
        IOLockLock(gFrame);
        gApart = true;
        const bool drawn = turnCopy(job.panel, job.panelBytes, job.panelStride, job.picture, job.pictureBytes, job.pictureStride, job.width, job.height, true);
        gApart = false;
        IOLockUnlock(gFrame);
        IOLockLock(gLaterLock);
        gLaterBusy = false;                 // before the end is told: the next picture may be handed over from in there
        IOLockUnlock(gLaterLock);
        job.ended(job.display, job.request, drawn);
        job.from->release();
        job.to->release();
        job.display->release();
    }
}

}  // namespace

// The same as baldur_panel_turn_copy of a picture the GPU has drawn, but it returns at once and calls ended, from another thread, when the picture is
// on its way to the panel. False: not now, or not at all; nothing was done. Called on the display's work loop only. from and to: what keeps the
// picture's and the panel's memory mapped.
extern "C" bool baldur_panel_turn_later(baldur_turn_ended ended, OSObject *display, const void *request, OSObject *to, volatile void *panel, uint64_t panelBytes,
                                        uint64_t panelStride, OSObject *from, const void *picture, uint64_t pictureBytes, uint64_t pictureStride,
                                        uint32_t width, uint32_t height)
{
    if (gAsync == ~0u) {
        uint32_t value = 0;
        (void)PE_parse_boot_argn("baldur-turn-async", &value, sizeof(value));
        if (!gFrame) gFrame = IOLockAlloc();
        gLaterLock = value && gFrame ? IOLockAlloc() : nullptr;
        thread_t thread = nullptr;
        const bool good = gLaterLock && kernel_thread_start(apart, nullptr, &thread) == KERN_SUCCESS;
        if (good) thread_deallocate(thread);
        gAsync = good ? value : 0;
        if (value) IOLog("BALDUR Turn: a thread of its own turns %s: %s\n", value == 2 ? "every other 512 pictures" : "the pictures", good ? "ready" : "FAILED");
    }
    if (!gAsync || !ended || !display || !from || !to || (gAsync == 2 && (gAsyncTurns++ & 512))) return false;
    IOLockLock(gLaterLock);
    const bool free = !gLaterGiven && !gLaterBusy;
    if (free) {
        display->retain();
        from->retain();
        to->retain();
        gLater = {ended, display, from, to, request, panel, panelBytes, panelStride, picture, pictureBytes, pictureStride, width, height};
        gLaterGiven = true;
        IOLockWakeup(gLaterLock, &gLaterGiven, true);
    }
    IOLockUnlock(gLaterLock);
    return free;
}

// macOS has handed a picture over whose pixels go to the panel one to one; the GPU may still be drawing it. Asked again and again until it is not,
// so only the first time counts. Called on the display's work loop, before it waits for the GPU. swapped: when, 0: not known.
extern "C" void baldur_panel_turn_ahead(const void *request, uint64_t swapped, void *memory, uint64_t offset, uint64_t stride, uint32_t width, uint32_t height,
                                        bool gpuDrawn, bool named)
{
    if (request == gAhead.request && swapped == gAhead.swapped) return;
    gAhead = {request, swapped, memory, offset, stride, width, height, gpuDrawn && swapped};
    if (named && gCount.named++ == 0) IOLog("BALDUR Turn: macOS has named the part that changed: worth using after all\n");
    if ((gpuMode() & 3) != 2 || !gFrame) return;
    IOLockLock(gFrame);
    gpuDrop();                              // of a swap that was given up
    (void)gpuStart();
    IOLockUnlock(gFrame);
}

// The boot loader's buffer has been drawn into by somebody else.
extern "C" void baldur_panel_turn_forget(void)
{
    if (!gFrame) return;
    IOLockLock(gFrame);
    gTiles.forget();
    gLift.buffers.forget();
    lastForget();                           // what is shown is not the last picture any more
    IOLockUnlock(gFrame);
}

// ---- the keyboard's side: PanelLiftNode.cpp ----

// How the fingers are to be taken, as baldur_lift::Zone; 0: nothing is lifted. For BaldurTouch.cpp, at any time.
extern "C" uint32_t baldur_panel_lift_zone(void)
{
    const uint32_t z = __atomic_load_n(&gZone, __ATOMIC_ACQUIRE);
    return z && !baldur_panel_desktop() && !baldur_panel_large() ? z : 0;
}

// True: from now on baldur_panel_lift may be called. False: there is nothing to lift yet.
extern "C" bool baldur_panel_lift_begin(void)
{
    static bool running;
    if (!gFrame) return false;
    IOLockLock(gFrame);
    thread_t thread = nullptr;
    if (!running && gWidth && kernel_thread_start(glide, nullptr, &thread) == KERN_SUCCESS) {
        thread_deallocate(thread);
        running = true;
    }
    if (running && !gLift.used) {
        gLift.buffers.forget();
        gLift.motion = {}, gLift.shown = {0, 0}, gLift.stuck = gLift.counting = false;
        gLift.used = true;
    }
    IOLockUnlock(gFrame);
    return running;
}

// The keyboard has gone, whatever the reason: at once as if it had never been there. No one looks at the layer after this.
extern "C" void baldur_panel_lift_end(void)
{
    if (!gFrame) return;
    IOLockLock(gFrame);
    if (gLift.used) {
        gLift.layer = nullptr, gLift.rows = 0;
        gLift.motion = {}, gLift.counting = false;
        if (gLift.shown != baldur_lift::View{0, 0}) (void)again({0, 0});      // without: macOS's next picture
        gLift.shown = {0, 0};
        tellZone();
        gLift.used = false;
        unseen();
        lastForget();
    }
    IOLockUnlock(gFrame);
}

// One change: the keyboard's picture, how much of it is to be seen and how far macOS's goes up. layer: all rows, 4 bytes a pixel, without gaps; the
// one before is not looked at any more when this returns. first, rows: what is different in it. keys == 0: the keyboard goes, layer is ignored.
// width, height: of macOS's picture as the keyboard believes. The numbers have been looked at (baldur_lift::good).
extern "C" bool baldur_panel_lift(const uint8_t *layer, uint32_t width, uint32_t height, uint32_t keys, uint32_t first, uint32_t rows, uint32_t shift, bool jump)
{
    if (!gFrame) return false;
    IOLockLock(gFrame);
    const bool good = gLift.used && width == gWidth && height == gHeight && gPanelStride && (!keys || (!baldur_panel_desktop() && !baldur_panel_large()));
    if (good) {
        if (keys) {
            const bool same = gLift.layer && gLift.rows == keys && gLift.width == width && gLift.height == height;
            gLift.layer = layer, gLift.width = width, gLift.height = height, gLift.rows = keys;
            if (same) gLift.bands.mark(first, rows);
            else gLift.bands.all();
        }
        const baldur_lift::View to = {keys, shift};
        if (gLift.layer && to != gLift.motion.to) {
            const uint64_t now = nowNs();
            gLift.motion.start(to, now, gLift.rows, jump || (baldur_screen_lit && !baldur_screen_lit()));
            gLift.stuck = false;
            gLift.counting = gLift.motion.moving;
            gLift.pictures = 0, gLift.longest = 0, gLift.began = gLift.before = now;
        }
        if (keys && gLift.shown == to) {                            // else what draws the next step takes it along
            // A key that is held down: into the buffer that is being shown. A new one for every touch would cost the processors a whole picture.
            auto *shown = static_cast<uint8_t *>(const_cast<void *>(const_cast<const void *>(baldur_scan_picture())));
            const baldur_turn::Job all = {nullptr, 0, shown, gPanelStride, width, height, baldur_panel_turn(), false};
            if (shown && gPanelBytes / gPanelStride == width) drawKeys(all, gLift.shown);
        }
        tellZone();
        IOLockWakeup(gFrame, &gLift, true);
    }
    IOLockUnlock(gFrame);
    return good;
}

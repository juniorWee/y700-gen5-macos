// SPDX-License-Identifier: BSD-2-Clause-Patent
// DisplayPort over the bottom USB-C connector of the TB323FU: the thread, the memory for the picture and the hooks for the power firmware's
// channel. What it does is in BaldurDpEngine.h, the display macOS sees in BaldurDpDisplay.cpp.
//
// Boot arguments: baldur-dp=0 nothing (default), 1 listens to the connector and logs, 2 works.
// baldur-dp-display=0: no display for macOS, the monitor shows colour bars. baldur-dp-mode=1080: 1920x1080 at 60 Hz before the monitor's own
// wish. baldur-dp-wide=0: no pictures that need two pixels a clock or two mixers (over 2560 wide or 300 MHz). baldur-dp-rate=1..4: at most RBR,
// HBR, HBR2, HBR3. baldur-dp-test=<s>: the DisplayPort block's own test picture for so long before the display controller's.
// baldur-dp-pretend=<s>: a monitor that is not there (BaldurDpPretend.h); baldur-dp-pretend-cycle=<s>: that monitor pulled every so many seconds
// and plugged in again as long after (at most 600).
// baldur-dp-wait=2: the thread that copies the pictures sleeps while it waits for the GPU and for the refresh (BaldurDpWait.h); absent or 1: it asks.
// baldur-dp-audio=1 looks what sound the monitor takes, 2 plays (BaldurDpSound.h).
// baldur-dp-direct, on unless given as 0 (log 195 proved it): the display controller reads macOS's own surface where a picture is the whole screen, no copy
// (BaldurDpDirect.h, BaldurDpSmmu.h); 2: and the processor's cache is cleaned of the surface first, should stale pixels show. 0: every picture is copied, the way back. debug.baldur_dp_direct
// changes it while running.
#include "BaldurDpDirect.h"
#include "BaldurDpDisplay.h"
#include "BaldurDpEngine.h"
#include "BaldurDpPretend.h"
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLocks.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <sys/sysctl.h>

extern "C" boolean_t ml_set_interrupts_enabled(boolean_t on);
extern "C" vm_offset_t ml_io_map_wcomb(vm_offset_t physical, vm_size_t bytes);
extern "C" void flush_dcache64(addr64_t address, unsigned bytes, int physical);
extern "C" void baldur_controller_use(bool on) __attribute__((weak_import));     // PanelScan.cpp
// package/BaldurAudio/BaldurAudioDp.cpp; a kernel without the sound driver has neither.
extern "C" bool baldur_audio_dp_on(const char *name, const char *maker, uint32_t product) __attribute__((weak_import));
extern "C" bool baldur_audio_dp_off(bool leaves, uint32_t ms) __attribute__((weak_import));
// package/BaldurUsb (BaldurUsb.cpp): what is plugged into a connector; stand-in in package/BaldurDrivers/BaldurDriverDefaults.c.
extern "C" void baldur_usb_plug(unsigned connector, unsigned source, int present, int monitor);

namespace {

PlugLine gPlug;
Engine gEngine;
IOLock *gShow;                                                      // the display path's address registers, against the thread's start and stop
bool gLive, gBars, gFramesBad;
uint8_t *gFrame[2];
uint32_t gLevel, gStarted, gPretend, gPretendCycle;
volatile int gPretendWish = -1;                                     // sysctl debug.baldur_dp_pretend: 1 plug the pretended monitor in now, 0 pull it
struct sysctl_oid gPretendOid;

// ---- direct scan-out: the table, the windows and what is on the screen. gDirectLock, then gShow. ------------------------------------------------
struct Direct {
    baldur_dp_direct::Table table;
    IOBufferMemoryDescriptor *tableMemory;
    uint64_t *pages;                                                // the physical pages of one surface while it is mapped
    baldur_dp_direct::Windows windows;
    IOMemoryDescriptor *held[baldur_dp_direct::kWindows];           // retained and prepared while in a window
    baldur_dp_direct::Latch latch;
    bool latchPending, bad;                                         // a flush not yet taken up; given up for this plug
    int pendingWindow, shown;                                       // the window that flush shows, and the one on the screen; -1: our frame
    struct {int window; uint32_t address, stride, w, h;} last;     // the last direct picture: shown again when the mode restarts in place
    uint32_t underrunsAt, mapped, faultsSeen;
};
Direct gDirect;
IOLock *gDirectLock;
volatile uint32_t gDirectLevel;                                     // sysctl debug.baldur_dp_direct
struct sysctl_oid gDirectOid;

int directSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request)
{
    int changed = 0;
    uint32_t wanted = __atomic_load_n(&gDirectLevel, __ATOMIC_RELAXED);
    const int error = sysctl_io_number(request, wanted, sizeof wanted, &wanted, &changed);
    if (error || !changed) return error;
    if (wanted > 2) return EINVAL;
    __atomic_store_n(&gDirectLevel, wanted, __ATOMIC_RELAXED);
    return 0;
}

void cleanTable(uint32_t offset, uint32_t bytes)                    // the SMMU walks memory, not our cache
{
    const uint8_t *at = reinterpret_cast<const uint8_t *>(gDirect.table.word) + offset;
    for (uint32_t i = 0; i < bytes; i += 64) __asm__ volatile("dc cvac, %0" ::"r"(at + i) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

bool buildTable()
{
    using namespace baldur_dp_direct;
    const uint32_t bytes = kTablePages * kPage;
    IOBufferMemoryDescriptor *m = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, IOOptionBits(kIODirectionInOut) | IOOptionBits(kIOMemoryPhysicallyContiguous), bytes,
                                                                                   0xffffff000ull);
    if (!m || m->prepare() != kIOReturnSuccess) {
        OSSafeReleaseNULL(m);
        return false;
    }
    IOByteCount length = 0;
    const addr64_t pa = m->getPhysicalSegment(0, &length, kIOMemoryMapperNone);
    gDirect.pages = static_cast<uint64_t *>(IOMallocData(kPagesPerWindow * sizeof(uint64_t)));
    if (!pa || (pa & 0xfff) || length < bytes || !m->getBytesNoCopy() || !gDirect.pages) {
        dp_log("no memory for the direct scan-out's table");
        m->complete();
        m->release();
        return false;
    }
    gDirect.table = {static_cast<uint64_t *>(m->getBytesNoCopy()), pa};
    gDirect.table.build();
    cleanTable(0, bytes);
    gDirect.tableMemory = m;
    gDirect.shown = gDirect.pendingWindow = gDirect.last.window = -1;
    return true;
}

// Under gDirectLock and gShow: the flush before, if any, has been taken up; then the windows it freed are free.
bool settled()
{
    Direct &d = gDirect;
    if (!d.latchPending) return true;
    if (!d.latch.done(gEngine.scan.frames(), gEngine.scan.shown(), gEngine.scan.reading(0))) return false;
    d.latchPending = false;
    d.windows.busy = d.pendingWindow >= 0 ? 1u << d.pendingWindow : 0;
    d.shown = d.pendingWindow;
    return true;
}
// Under gDirectLock and gShow, live: the controller takes the picture at address from the next refresh on.
void flush(int window, uint32_t address, uint32_t stride)
{
    Direct &d = gDirect;
    const uint32_t frame = gEngine.scan.frames();
    gEngine.scan.show(address, stride);
    d.latch.flushed(frame, address);
    d.latchPending = true;
    d.pendingWindow = window;
    if (window >= 0) d.windows.busy |= 1u << window;
}
void giveUp(const char *why);
// Black, the TLB rid of the window, and only then the surface let go of: the controller cannot reach its pages any more. false: the TLB did not say so.
bool emptyWindow(unsigned w)
{
    Direct &d = gDirect;
    (void)d.table.fill(w, nullptr, 0);
    uint32_t offset = 0, bytes = 0;
    baldur_dp_direct::Table::filled(w, &offset, &bytes);
    cleanTable(offset, bytes);
    const bool gone = gEngine.translation.invalidate();
    if (!gone) giveUp("the SMMU does not finish a TLB invalidation");
    else if (d.held[w]) {
        d.held[w]->complete();
        d.held[w]->release();
        d.held[w] = nullptr;
    }
    d.windows.slot[w] = {};
    return gone;
}
// Under gDirectLock: the surface's pages in a window. >= 0: the window; -1: none free; -2: its pages cannot be had. A window on the screen is
// never written to.
int mapInto(IOMemoryDescriptor *memory, uint64_t used)
{
    using namespace baldur_dp_direct;
    Direct &d = gDirect;
    int w = d.windows.find(memory);
    if (w >= 0 && uint64_t(d.windows.slot[w].pages) * kPage >= used) {
        d.windows.touch(w);
        return w;
    }
    if (w >= 0 && (d.windows.busy >> w & 1)) return -1;
    if (w < 0 && (w = d.windows.pick()) < 0) return -1;
    uint32_t n = 0;                                                 // the pages first: a mapping is only replaced by a complete one
    const bool keep = d.held[w] == memory;
    if (!keep && memory->prepare() != kIOReturnSuccess) return -2;
    for (uint64_t at = 0; at < used;) {
        IOByteCount length = 0;
        const addr64_t pa = memory->getPhysicalSegment(at, &length, kIOMemoryMapperNone);
        if (!pa || !length || (pa & (kPage - 1)) || (pa + length) >> 40 || ((length & (kPage - 1)) && at + length < used)) break;
        for (uint64_t p = 0; p < length && n < kPagesPerWindow; p += kPage) d.pages[n++] = pa + p;
        at += length;
        if (at < used && n == kPagesPerWindow) break;
    }
    if (uint64_t(n) * kPage < used) {
        if (!keep) memory->complete();
        return -2;
    }
    if (d.held[w] && !keep && !emptyWindow(unsigned(w))) {
        memory->complete();
        return -2;
    }
    if (!keep) {
        memory->retain();
        d.held[w] = memory;
    }
    (void)d.table.fill(unsigned(w), d.pages, n);
    uint32_t offset = 0, bytes = 0;
    Table::filled(unsigned(w), &offset, &bytes);
    cleanTable(offset, bytes);
    if (!gEngine.translation.invalidate()) {
        giveUp("the SMMU does not finish a TLB invalidation");
        return -2;
    }
    d.windows.take(unsigned(w), memory, n);
    ++d.mapped;
    return w;
}
void giveUp(const char *why)                                        // under gDirectLock: the copy path from now on; the windows stay as they are
{
    Direct &d = gDirect;
    if (d.bad) return;
    d.bad = true;
    d.latchPending = false;
    for (unsigned w = 0; w < baldur_dp_direct::kWindows; ++w)
        if (d.windows.slot[w].key) d.windows.busy |= 1u << w;
    uint32_t e2 = 0;
    const uint32_t e1 = gEngine.scan.errors(0, &e2);
    dp_log("direct scan-out is given up for this plug: %s (pipe error words %08x %08x, frame %u, reads %#x)", why, e1, e2, gEngine.scan.frames(), gEngine.scan.reading(0));
}
// Under gDirectLock: a plug, or the mode started again in place. The last direct picture is shown again where it still fits, or the monitor
// would keep the frame of a copy made long ago (macOS draws a still picture only once).
void directAgain(bool plugged)
{
    Direct &d = gDirect;
    if (!d.tableMemory) return;
    IOLockLock(gShow);
    d.windows.busy = 0;
    d.latchPending = false;
    d.shown = -1;
    d.underrunsAt = gEngine.scan.underruns;
    if (plugged) d.bad = false, d.last.window = -1;
    if (!d.bad && d.last.window >= 0 && d.windows.slot[d.last.window].key && gLive && gEngine.scan.width == d.last.w && gEngine.scan.height == d.last.h)
        flush(d.last.window, d.last.address, d.last.stride);
    IOLockUnlock(gShow);
}

int pretendSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request)
{
    int changed = 0;
    int wanted = __atomic_load_n(&gPretendWish, __ATOMIC_RELAXED);
    const int error = sysctl_io_number(request, wanted, sizeof wanted, &wanted, &changed);
    if (error || !changed) return error;
    if (wanted < 0 || wanted > 1) return EINVAL;
    __atomic_store_n(&gPretendWish, wanted, __ATOMIC_RELEASE);
    return 0;
}

uint32_t argument(const char *name, uint32_t otherwise)
{
    uint32_t value = otherwise;
    return PE_parse_boot_argn(name, &value, sizeof value) ? value : otherwise;
}

// Ordinary memory, not a device's: copies store at any address, and a device mapping stops the machine there. Which one it is decides the kernel
// (patches/xnu-12377/0108-baldur-scanout-writecombine.patch), so it is asked.
bool ordinary(const void *at)
{
    uint64_t par;
    const boolean_t was = ml_set_interrupts_enabled(false);         // another thread's question must not come between
    __asm__ volatile("at s1e1r, %1\n isb\n mrs %0, par_el1" : "=r"(par) : "r"(at));
    (void)ml_set_interrupts_enabled(was);
    return !(par & 1) && par >> 60;
}

bool openFrames()
{
    if (gFrame[1]) return true;
    if (gFramesBad) return false;
    for (unsigned i = 0; i < 2; ++i) {
        uint8_t *frame = reinterpret_cast<uint8_t *>(ml_io_map_wcomb(kFrame[i], kFrameBytes));
        if (frame && !ordinary(frame)) {
            dp_log("memory at %#llx is mapped like a device: patch 0108 of the kernel lacks it", kFrame[i]);
            gFramesBad = true;
            return false;
        }
        bool holds = frame != nullptr;
        for (unsigned pass = 0; holds && pass < 2; ++pass) {        // a different value in each place, twice: no mirror, nothing read-only
            for (uint32_t at = 0; at < kFrameBytes; at += 65536) *reinterpret_cast<volatile uint32_t *>(frame + at) = at ^ (pass ? 0xa5a5a5a5u : 0) ^ i;
            __asm__ volatile("dsb sy" ::: "memory");
            for (uint32_t at = 0; at < kFrameBytes && holds; at += 65536) holds = *reinterpret_cast<volatile uint32_t *>(frame + at) == (at ^ (pass ? 0xa5a5a5a5u : 0) ^ i);
        }
        if (!holds) {
            dp_log("memory at %#llx does not hold what is written", kFrame[i]);
            gFramesBad = true;
            return false;
        }
        gFrame[i] = frame;
    }
    return true;
}

bool clearFrames(void *, const Mode &m)
{
    static const uint32_t kBars[8] = {0xffffffff, 0xffffff00, 0xff00ffff, 0xff00ff00, 0xffff00ff, 0xffff0000, 0xff0000ff, 0xff000000};
    if (!openFrames()) return false;
    gBars = !baldur_dp_display_ready();
    for (unsigned f = 0; f < 2; ++f)
        for (uint32_t y = 0; y < m.h; ++y) {
            volatile uint32_t *row = reinterpret_cast<volatile uint32_t *>(gFrame[f] + uint64_t(y) * m.w * 4);
            const bool edge = y < 8 || y >= m.h - 8u;
            for (uint32_t x = 0; x < m.w; ++x) {
                const uint32_t grey = x * 255 / (m.w - 1);
                row[x] = !gBars ? 0xff000000 : edge || x < 8 || x >= m.w - 8u ? 0xffffffff : y < m.h * 3u / 4 ? kBars[x * 8 / m.w] : 0xff000000 | grey * 0x10101;
            }
        }
    __asm__ volatile("dsb sy" ::: "memory");
    return true;
}

void live(bool plugged)                                             // the picture is there: direct scan-out starts afresh with it
{
    if (gDirectLock) IOLockLock(gDirectLock);
    IOLockLock(gShow);
    gLive = true;
    IOLockUnlock(gShow);
    if (gDirectLock) {
        directAgain(plugged);
        IOLockUnlock(gDirectLock);
    }
}

bool connectDisplay(void *, const ModeList &list, unsigned chosen, const uint8_t *edid, uint32_t bytes)
{
    if (!baldur_dp_display_ready()) return false;
    live(true);
    if (baldur_dp_display_connect(&list, chosen, edid, bytes)) return true;
    IOLockLock(gShow);
    gLive = false;
    IOLockUnlock(gShow);
    return false;
}

}  // namespace
extern "C" bool baldur_dp_live(void) {return __atomic_load_n(&gLive, __ATOMIC_RELAXED);}   // for package/BaldurIdle: a picture on the monitor
namespace {

void disconnectDisplay(void *)
{
    IOLockLock(gShow);
    gLive = false;
    IOLockUnlock(gShow);
    baldur_dp_display_disconnect();
}

void holdDisplay(void *)
{
    baldur_dp_display_hold(true);                                   // first: a picture under way is still shown, or it would be lost
    IOLockLock(gShow);
    gLive = false;
    IOLockUnlock(gShow);
}
void releaseDisplay(void *)
{
    live(false);
    baldur_dp_display_hold(false);
}

bool openSound(void *, const ModeList &list)
{
    return &baldur_audio_dp_on && baldur_audio_dp_on(soundName(list), list.maker, list.product);
}
bool closeSound(void *, bool leaves, uint32_t ms) {return !&baldur_audio_dp_off || baldur_audio_dp_off(leaves, ms);}

void run(void *, wait_result_t)
{
    if (!gEngine.link.open() || !gEngine.scan.open()) {
        dp_log("a register window cannot be mapped, stopped");
        __atomic_store_n(&gPlug.enabled, false, __ATOMIC_RELEASE);
        thread_terminate(current_thread());
        return;
    }
    gEngine.link.look();
    if (!gEngine.link.displayAwake()) dp_log("the display controller's clocks are off");
    else if (!gEngine.scan.choose(true, true) || !gEngine.scan.untranslated()) {
        dp_log("the display controller is not as expected: only listening");
        gEngine.level = 1;
    } else
        dp_log("free: path %u, pipes DMA %u and %u, mixers %u and %u", gEngine.scan.ctl, gEngine.scan.dma[0], gEngine.scan.dma[1], gEngine.scan.lm, gEngine.scan.lm + 1);
    dp_log("listening to the bottom connector (level %u)", gEngine.level);
    for (;;) IOSleep(gEngine.step());
}

void pretend(void *, wait_result_t)
{
    Engine &e = gEngine;
    for (const uint64_t until = dp_ms() + gPretend * 1000ull; dp_ms() < until && __atomic_load_n(&gPretendWish, __ATOMIC_ACQUIRE) != 1;) IOSleep(100);
    for (unsigned i = 0; i < 240 && !baldur_dp_display_ready(); ++i) IOSleep(500);
    pretendEdid(e.link.edid);
    const bool read = readEdid(e.link.edid, 256, e.list);
    const int chosen = read ? pickMode(e.list, 3, 4, 0, 2 * kMixerWidth, false) : -1;
    e.link.edidBytes = 256;
    e.onScreen = 0;
    if (chosen >= 0 && clearFrames(nullptr, e.list.mode[chosen]) && connectDisplay(nullptr, e.list, unsigned(chosen), e.link.edid, 256)) {
        e.chosen = unsigned(chosen);
        dp_log("a monitor is PRETENDED: mode %d of %u", chosen, e.list.count);
        uint64_t cycleAt = gPretendCycle ? dp_ms() + gPretendCycle * 1000ull : 0;
        bool attached = true;
        __atomic_store_n(&gPretendWish, -1, __ATOMIC_RELEASE);
        for (;;) {
            IOSleep(50);
            const int asked = __atomic_exchange_n(&gPretendWish, -1, __ATOMIC_ACQ_REL);
            if (asked == 0 && attached) {                            // the lab pulls the monitor
                disconnectDisplay(nullptr);
                attached = false;
                dp_log("the pretended monitor is pulled (sysctl)");
                continue;
            }
            if (asked == 1 && !attached) {                           // and plugs it in again
                e.onScreen = 0;
                __atomic_store_n(&e.wantedMode, -1, __ATOMIC_RELEASE);
                if (!clearFrames(nullptr, e.list.mode[chosen]) || !connectDisplay(nullptr, e.list, unsigned(chosen), e.link.edid, 256)) {
                    dp_log("the pretended monitor could not be plugged in again (sysctl)");
                    break;
                }
                e.chosen = unsigned(chosen);
                attached = true;
                dp_log("the pretended monitor is plugged in again (sysctl): mode %d", chosen);
                continue;
            }
            if (!attached) continue;
            if (cycleAt && dp_ms() >= cycleAt) {                    // pulled and plugged in again, as a cable would be: hot plug 0, then 1
                disconnectDisplay(nullptr);
                dp_log("the pretended monitor is pulled for %u s", gPretendCycle);
                IOSleep(gPretendCycle * 1000);
                e.onScreen = 0;
                __atomic_store_n(&e.wantedMode, -1, __ATOMIC_RELEASE);
                if (!clearFrames(nullptr, e.list.mode[chosen]) || !connectDisplay(nullptr, e.list, unsigned(chosen), e.link.edid, 256)) {
                    dp_log("the pretended monitor could not be plugged in again");
                    break;
                }
                e.chosen = unsigned(chosen);
                dp_log("the pretended monitor is plugged in again: mode %d", chosen);
                cycleAt = dp_ms() + gPretendCycle * 1000ull;
                continue;
            }
            const int wish = __atomic_exchange_n(&e.wantedMode, -1, __ATOMIC_ACQ_REL);
            if (wish < 0 || unsigned(wish) >= e.list.count) continue;
            holdDisplay(nullptr);
            IOSleep(400);                                           // about what a real one takes
            e.chosen = unsigned(wish);
            releaseDisplay(nullptr);
            dp_log("mode %d is shown (pretended), macOS goes on", wish);
        }
    }
    dp_log("no monitor could be pretended (mode %d, ready %d)", chosen, baldur_dp_display_ready());
    thread_terminate(current_thread());
}

}  // namespace

// Before macOS's window server looks for displays: from baldur_drivers_start(), not with the other drivers.
extern "C" void baldur_dp_early(void)
{
    if (argument("baldur-dp", 0) >= 2 && argument("baldur-dp-display", 1)) baldur_dp_display_publish();
}

extern "C" void baldur_dp_start(void)
{
    gLevel = argument("baldur-dp", 0);
    if (!gLevel || __atomic_exchange_n(&gStarted, 1, __ATOMIC_ACQ_REL)) return;
    if (gLevel >= 2 && argument("baldur-usb", 0) >= 3) {
        dp_log("the USB driver uses the combo PHY (baldur-usb=3): only listening. With baldur-usb=2 both work");
        gLevel = 1;
    }
    gShow = IOLockAlloc();
    if (!gShow) return;
    gPretend = argument("baldur-dp-pretend", 0);
    gPretendCycle = argument("baldur-dp-pretend-cycle", 0);
    if (gPretendCycle > 600) gPretendCycle = 600;
    if (gPretend) {
        thread_t thread = nullptr;
        gEngine.wantedMode = -1;
        gPretendOid.oid_parent = &sysctl__debug_children;
        gPretendOid.oid_number = OID_AUTO;
        gPretendOid.oid_kind = CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_OID2;
        gPretendOid.oid_name = "baldur_dp_pretend";
        gPretendOid.oid_handler = pretendSysctl;
        gPretendOid.oid_fmt = "I";
        gPretendOid.oid_descr = "BaldurDp: 1 plugs the pretended monitor in now, 0 pulls it";
        gPretendOid.oid_version = SYSCTL_OID_VERSION;                // without it the kernel drops an OID2 entry: "unknown oid" (round 71)
        sysctl_register_oid(&gPretendOid);
        if (kernel_thread_start(pretend, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
        return;
    }
    const uint32_t rate = argument("baldur-dp-rate", kRates), test = argument("baldur-dp-test", 0), direct = argument("baldur-dp-direct", 1);   // on since log 195 proved it; =0 is the way back
    if (gLevel >= 2 && direct && direct <= 2 && (gDirectLock = IOLockAlloc()) && buildTable()) {
        gDirectLevel = direct;
        gEngine.tablePa = gDirect.table.pa;
        gDirectOid.oid_parent = &sysctl__debug_children;
        gDirectOid.oid_number = OID_AUTO;
        gDirectOid.oid_kind = CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_OID2;
        gDirectOid.oid_name = "baldur_dp_direct";
        gDirectOid.oid_handler = directSysctl;
        gDirectOid.oid_fmt = "IU";
        gDirectOid.oid_descr = "BaldurDp: 0 copies every picture for the monitor, 1 lets the display controller read macOS's surface, 2 cleans the cache first";
        gDirectOid.oid_version = SYSCTL_OID_VERSION;
        sysctl_register_oid(&gDirectOid);
        dp_log("direct scan-out (baldur-dp-direct=%u): table at %#llx, %u windows of %u MiB from %#x", direct, static_cast<unsigned long long>(gDirect.table.pa),
               baldur_dp_direct::kWindows, baldur_dp_direct::kWindowBytes >> 20, baldur_dp_direct::kWindowBase);
    } else if (direct)
        dp_log("direct scan-out (baldur-dp-direct=%u) is not available: every picture is copied", direct);
    gEngine.link.rateLimit = rate >= 1 && rate <= kRates ? rate : kRates;
    if (&baldur_controller_use) gEngine.controller = baldur_controller_use;
    gEngine.display = {nullptr, connectDisplay, disconnectDisplay, clearFrames, holdDisplay, releaseDisplay};
    const uint32_t sound = argument("baldur-dp-audio", 0);
    gEngine.sound.level = sound > 2 ? 0 : sound;
    gEngine.sound.sink = {nullptr, openSound, closeSound};
    gEngine.begin(&gPlug, gLevel, int(argument("baldur-dp-mode", 0)), !argument("baldur-dp-wide", 1), (test > 60 ? 60 : test) * 1000);
    __atomic_store_n(&gPlug.enabled, true, __ATOMIC_RELEASE);
    thread_t thread = nullptr;
    if (kernel_thread_start(run, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else __atomic_store_n(&gPlug.enabled, false, __ATOMIC_RELEASE);
}

extern "C" void constructDisplayClass(void) __asm("__GLOBAL__sub_I_BaldurDpDisplay.cpp");
extern "C" void baldur_dp_display_class(void) {constructDisplayClass();}

// ---- for the display ------------------------------------------------------------------------------------------------------------------

extern "C" void baldur_dp_request_mode(int index) {__atomic_store_n(&gEngine.wantedMode, index, __ATOMIC_RELEASE);}
extern "C" bool baldur_dp_mode_waits(void) {return __atomic_load_n(&gEngine.wantedMode, __ATOMIC_ACQUIRE) >= 0;}
extern "C" uint8_t *baldur_dp_frame(unsigned which) {return gFrame[which & 1];}
extern "C" bool baldur_dp_show(unsigned which)
{
    const bool direct = gDirect.tableMemory != nullptr;
    if (direct) IOLockLock(gDirectLock);
    IOLockLock(gShow);
    const bool live = gLive;
    if (live) {
        if (direct && gEngine.translation.active()) {               // a window on the screen is free once this is taken up; the copy is the last picture now
            flush(-1, uint32_t(kFrame[which & 1]), gEngine.scan.width * 4);
            gDirect.last.window = -1;
        } else if (!gPretend) gEngine.scan.show(uint32_t(kFrame[which & 1]));
        gEngine.onScreen = which & 1;
    }
    IOLockUnlock(gShow);
    if (direct) IOLockUnlock(gDirectLock);
    return live;
}
extern "C" bool baldur_dp_shown(void)
{
    IOLockLock(gShow);
    const bool shown = !gLive || gPretend || gEngine.scan.shown();
    IOLockUnlock(gShow);
    return shown;
}
// For baldur-dp-wait=2: ns since the monitor's last refresh and until the next one; false: not known.
extern "C" bool baldur_dp_refresh(uint64_t *since, uint64_t *left)
{
    IOLockLock(gShow);
    const bool known = gLive && !gPretend && gEngine.scan.place(since, left);
    IOLockUnlock(gShow);
    return known;
}
// ---- direct scan-out, for the copy thread -----------------------------------------------------------------------------------------------------

extern "C" unsigned baldur_dp_direct_level(void)
{
    return gDirect.tableMemory && !gPretend ? __atomic_load_n(&gDirectLevel, __ATOMIC_RELAXED) : 0;
}
extern "C" int baldur_dp_direct_show(void *memory, uint64_t offset, uint64_t stride, uint32_t width, uint32_t height, bool clean)
{
    using namespace baldur_dp_direct;
    Direct &d = gDirect;
    IOMemoryDescriptor *m = static_cast<IOMemoryDescriptor *>(memory);
    if (!d.tableMemory || !gEngine.translation.active()) return kDirectOff;
    IOLockLock(gDirectLock);
    if (!d.bad && gEngine.faults != d.faultsSeen) {
        d.faultsSeen = gEngine.faults;
        giveUp("the SMMU refused an access");
    }
    if (!d.bad && gEngine.scan.underruns - d.underrunsAt >= 3) giveUp("the controller underran three times");
    int got = kDirectOff;
    if (!d.bad) {
        IOLockLock(gShow);
        (void)settled();
        IOLockUnlock(gShow);
        const uint64_t used = offset + stride * height;
        const int w = mapInto(m, used);
        got = w == -1 ? kDirectNoWindow : w < 0 ? kDirectNoPages : kDirectShown;
        if (got == kDirectShown && clean)                          // the processor's cache may hold newer pixels than memory (software drawing)
            for (uint64_t at = offset; at < used;) {
                IOByteCount length = 0;
                const addr64_t pa = m->getPhysicalSegment(at, &length, kIOMemoryMapperNone);
                if (!pa || !length) {
                    got = kDirectNoPages;
                    break;
                }
                if (length > used - at) length = used - at;
                flush_dcache64(pa, unsigned(length), 1);
                at += length;
            }
        if (got == kDirectShown) {
            IOLockLock(gShow);
            if (gLive) {
                const uint32_t address = Windows::iova(unsigned(w), offset);
                flush(w, address, uint32_t(stride));
                d.last = {w, address, uint32_t(stride), width, height};
            } else got = kDirectGone;
            IOLockUnlock(gShow);
        }
    }
    IOLockUnlock(gDirectLock);
    return got;
}
extern "C" bool baldur_dp_direct_latched(void)
{
    IOLockLock(gDirectLock);
    IOLockLock(gShow);
    const bool done = !gLive || settled();
    IOLockUnlock(gShow);
    IOLockUnlock(gDirectLock);
    return done;
}
extern "C" void baldur_dp_direct_failed(const char *why)
{
    IOLockLock(gDirectLock);
    giveUp(why);
    IOLockUnlock(gDirectLock);
}
extern "C" void baldur_dp_direct_release(void)
{
    using namespace baldur_dp_direct;
    Direct &d = gDirect;
    if (!d.tableMemory) return;
    IOLockLock(gDirectLock);
    for (unsigned w = 0; w < kWindows; ++w)
        if (d.held[w]) (void)emptyWindow(w);
    d.windows = {};
    d.latchPending = false;
    d.shown = d.pendingWindow = d.last.window = -1;
    d.bad = false;
    IOLockUnlock(gDirectLock);
}
extern "C" void baldur_dp_direct_counts(uint32_t *mapped, uint32_t *faults)
{
    *mapped = gDirect.mapped;
    *faults = __atomic_load_n(&gEngine.faults, __ATOMIC_RELAXED);
}
extern "C" const char *baldur_dp_direct_why(void)
{
    return gEngine.tablePa || gEngine.translation.active() ? nullptr : gEngine.translation.why;   // set once by the engine's thread, then only read
}

// The pretended monitor's picture, for package/BaldurLab.
extern "C" bool baldur_dp_picture(const void **frame, uint32_t *width, uint32_t *height)
{
    if (!gPretend || !baldur_dp_live()) return false;
    const Mode &m = gEngine.list.mode[gEngine.chosen];
    *frame = gFrame[gEngine.onScreen & 1], *width = m.w, *height = m.h;
    return *frame != nullptr;
}

// ---- for the GLINK channel (BaldurBattery.cpp's link thread) ---------------------------------------------------------------------------

extern "C" void baldur_dp_pan_state(int up)
{
    gPlug.state(up != 0);
    if (!up) for (unsigned c = 0; c < 2; ++c) baldur_usb_plug(c, 0, -1, 0);     // the channel went: what this driver said about either connector is withdrawn
}
extern "C" void baldur_dp_pan_receive(const uint8_t *message, uint32_t bytes)
{
    PlugReport r;
    // The USB driver hears of every plug the firmware reports (mux 0: nothing there), whatever this driver makes of it. The notices come once
    // the firmware was asked for them (PlugLine::next, with baldur-dp=1 or 2), and only for the bottom connector so far (log 153, 28 December).
    if (decodePlug(message, bytes, r) && r.port < 2) baldur_usb_plug(r.port, 0, r.mux != 0, r.display);
    gPlug.receive(message, bytes);
}
extern "C" int baldur_dp_pan_next(uint32_t message[6]) {return gPlug.next(message);}
extern "C" void baldur_dp_pan_sent(int ok) {gPlug.sent(ok != 0);}
extern "C" uint32_t baldur_dp_pan_pace(uint32_t ms) {return __atomic_load_n(&gPlug.enabled, __ATOMIC_ACQUIRE) && ms > 50 ? 50 : ms;}

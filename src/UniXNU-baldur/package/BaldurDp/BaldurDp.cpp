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
#include "BaldurDpDisplay.h"
#include "BaldurDpEngine.h"
#include "BaldurDpPretend.h"
#include <IOKit/IOLocks.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <sys/sysctl.h>

extern "C" boolean_t ml_set_interrupts_enabled(boolean_t on);
extern "C" vm_offset_t ml_io_map_wcomb(vm_offset_t physical, vm_size_t bytes);
// package/BaldurAudio/BaldurAudioDp.cpp; a kernel without the sound driver has neither.
extern "C" bool baldur_audio_dp_on(const char *name, const char *maker, uint32_t product) __attribute__((weak_import));
extern "C" bool baldur_audio_dp_off(bool leaves, uint32_t ms) __attribute__((weak_import));

namespace {

PlugLine gPlug;
Engine gEngine;
IOLock *gShow;                                                      // the display path's address registers, against the thread's start and stop
bool gLive, gBars, gFramesBad;
uint8_t *gFrame[2];
uint32_t gLevel, gStarted, gPretend, gPretendCycle;
volatile int gPretendWish = -1;                                     // sysctl debug.baldur_dp_pretend: 1 plug the pretended monitor in now, 0 pull it
struct sysctl_oid gPretendOid;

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

bool connectDisplay(void *, const ModeList &list, unsigned chosen, const uint8_t *edid, uint32_t bytes)
{
    if (!baldur_dp_display_ready()) return false;
    IOLockLock(gShow);
    gLive = true;
    IOLockUnlock(gShow);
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
    IOLockLock(gShow);
    gLive = true;
    IOLockUnlock(gShow);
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
    const uint32_t rate = argument("baldur-dp-rate", kRates), test = argument("baldur-dp-test", 0);
    gEngine.link.rateLimit = rate >= 1 && rate <= kRates ? rate : kRates;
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
    IOLockLock(gShow);
    const bool live = gLive;
    if (live) {
        if (!gPretend) gEngine.scan.show(uint32_t(kFrame[which & 1]));
        gEngine.onScreen = which & 1;
    }
    IOLockUnlock(gShow);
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
// The pretended monitor's picture, for package/BaldurLab.
extern "C" bool baldur_dp_picture(const void **frame, uint32_t *width, uint32_t *height)
{
    if (!gPretend || !baldur_dp_live()) return false;
    const Mode &m = gEngine.list.mode[gEngine.chosen];
    *frame = gFrame[gEngine.onScreen & 1], *width = m.w, *height = m.h;
    return *frame != nullptr;
}

// ---- for the GLINK channel (BaldurBattery.cpp's link thread) ---------------------------------------------------------------------------

extern "C" void baldur_dp_pan_state(int up) {gPlug.state(up != 0);}
extern "C" void baldur_dp_pan_receive(const uint8_t *message, uint32_t bytes) {gPlug.receive(message, bytes);}
extern "C" int baldur_dp_pan_next(uint32_t message[6]) {return gPlug.next(message);}
extern "C" void baldur_dp_pan_sent(int ok) {gPlug.sent(ok != 0);}
extern "C" uint32_t baldur_dp_pan_pace(uint32_t ms) {return __atomic_load_n(&gPlug.enabled, __ATOMIC_ACQUIRE) && ms > 50 ? 50 : ms;}

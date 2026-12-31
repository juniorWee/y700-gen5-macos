// SPDX-License-Identifier: BSD-2-Clause-Patent
// A mouse the kernel pretends, for a drag nobody makes (docs/baldur-mouse.md). With baldur-mouse=1 only. It is a HID pointing device of macOS's own
// kind: an IOHIDDevice (BaldurHidDevice.cpp), served by IOHIDEventDriver as a USB mouse's is, so from the device up the reports take the path a USB
// mouse's take, and only USB itself is not in it: a window dragged by this mouse as unevenly as by a USB mouse clears USB; dragged evenly, it points
// at USB or the hub. MousePlay.h says what it plays and records; /dev/baldurmouse (root only) takes the commands and gives the record back:
// package/BaldurDesktop/mouse/baldur-mousedrag.m plays and measures. The reports are handed over by a thread of its own that sleeps until each is
// due, without the leeway the kernel gives ordinary sleeps; the record says how late each was. Every play ends with the button up: a drag's last
// report releases, a stop releases first, and when the program that asked is gone (its device closed) the play is stopped the same way.
// sysctl debug.baldur_mouse: 1 while the device is there; writing 0 stops a play, with the button up.
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <stdint.h>
#include <string.h>
#include <sys/conf.h>
#include <sys/errno.h>
#include <sys/sysctl.h>
#include <sys/uio.h>
#include "BaldurHidDevice.h"
#include "MousePlay.h"

namespace {
using namespace baldur_mouse;

#define mouse_log(format, ...) IOLog("BALDUR Mouse: " format "\n", ##__VA_ARGS__)

uint32_t gMode, gStarted, gThere;           // gThere: the device and the node are there (sysctl debug.baldur_mouse reads it)
IOLock *gLock;                              // the player and the counts of the play on
Player *gPlayer;
Ring *gRing;
IOService *gDevice;
IOBufferMemoryDescriptor *gReport;
IOLock *gReader;                            // one reader of the record at a time
uint32_t gPlayed, gLateOnes, gWorstUs, gErrors;   // of the play on: reports, those over a quarter of an interval late, the worst, errors of the hand-over
uint64_t gPlayBegan;
int gSleep;                                 // the worker sleeps on this
struct sysctl_oid gOid;

uint64_t nanoseconds(uint64_t ticks)
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(ticks, &ns);
    return ns;
}
uint64_t ticksOf(uint64_t ns)
{
    uint64_t ticks = 0;
    nanoseconds_to_absolutetime(ns, &ticks);
    return ticks;
}
uint64_t nowNs() { return nanoseconds(mach_absolute_time()); }

void nap(uint64_t untilNs)                  // precise: no leeway; a wake-up on gSleep ends it early
{
    if (assert_wait_deadline_with_leeway(event_t(&gSleep), THREAD_UNINT, TIMEOUT_URGENCY_SYS_CRITICAL, ticksOf(untilNs), 0) == THREAD_WAITING)
        (void)thread_block(THREAD_CONTINUE_NULL);
}

void playEnded()                            // under gLock
{
    const uint32_t ms = uint32_t((nowNs() - gPlayBegan) / 1000000ull);
    mouse_log("played %u reports in %u ms at %u a second: %u late by over a quarter of an interval, the worst %u us, %u hand-over errors; the button is up",
              gPlayed, ms, gPlayer->getRate(), gLateOnes, gWorstUs, gErrors);
    gPlayed = gLateOnes = gWorstUs = gErrors = 0;
}

void handOver(const Report &r, uint64_t dueAt, uint32_t seq)
{
    uint8_t bytes[kReportBytes];
    bytesOf(r, bytes);
    memcpy(gReport->getBytesNoCopy(), bytes, kReportBytes);
    const uint64_t at = nowNs();
    IOReturn rc = baldur_hid_handle_report(gDevice, gReport, 0, 0);
    for (unsigned again = 0; rc != kIOReturnSuccess && r.kind == Release && again < 3; ++again) {   // a release must not be lost
        IOSleep(1);
        rc = baldur_hid_handle_report(gDevice, gReport, 0, 0);
    }
    const uint64_t late = at > dueAt ? at - dueAt : 0;
    gRing->add({at, late > 0xffffffffull ? 0xffffffffu : uint32_t(late), seq, r.dx, r.dy, r.buttons, r.kind});
    IOLockLock(gLock);
    ++gPlayed;
    if (rc != kIOReturnSuccess) ++gErrors;
    if (late * gPlayer->getRate() * 4 > 1000000000ull) ++gLateOnes;
    if (late / 1000 > gWorstUs) gWorstUs = uint32_t(late / 1000);
    IOLockUnlock(gLock);
    if (rc != kIOReturnSuccess && gErrors <= 3) mouse_log("report %u not taken: %#x", seq, rc);
}

// ---- /dev/baldurmouse ----------------------------------------------------------------------------------------------------------------------

int mouseRead(dev_t, struct uio *uio, int)
{
    int error = 0;
    IOLockLock(gReader);
    while (!error && uio_resid(uio) >= 128) {                       // two lines at most
        Handed h;
        uint64_t lost = 0;
        const bool more = gRing->next(h, lost);
        char line[96];
        int length = lost ? snprintf(line, sizeof line, "lost %llu\n", lost) : 0;
        if (length) error = uiomove(line, length, uio);
        if (!more || error) break;
        length = snprintf(line, sizeof line, "%u %llu %u %d %d %u %u\n", h.seq, h.ns, h.late, h.dx, h.dy, h.buttons, h.kind);
        error = uiomove(line, length, uio);
    }
    IOLockUnlock(gReader);
    return error;
}

int ask(const Plan &plan)                   // 0, or EBUSY while another play is on
{
    IOLockLock(gLock);
    const bool ok = gPlayer->start(plan, nowNs());
    if (ok && plan.what != Plan::Halt) {
        gPlayBegan = nowNs(), gPlayed = gLateOnes = gWorstUs = gErrors = 0;
        if (plan.what == Plan::Drag)
            mouse_log("plays a drag: the button pressed, %d/16 counts a report left and right, turning %d counts away, for %u ms, at %u reports a second%s, then released",
                      plan.step16, plan.amplitude, plan.ms, plan.unevenly ? 125 : gPlayer->getRate(), plan.unevenly ? " as unevenly as a wireless mouse's" : "");
        else mouse_log("plays a move of %d,%d counts over %u reports at %u a second", plan.dx, plan.dy, plan.reports, gPlayer->getRate());
    }
    IOLockUnlock(gLock);
    thread_wakeup(&gSleep);
    return ok ? 0 : EBUSY;
}

int mouseWrite(dev_t, struct uio *uio, int)
{
    char text[64];
    const user_ssize_t length = uio_resid(uio);
    if (length <= 0 || length >= user_ssize_t(sizeof text)) return EINVAL;
    if (const int error = uiomove(text, int(length), uio)) return error;
    Plan plan;
    uint32_t rate = 0;
    if (!parse(text, uint32_t(length), plan, rate)) return EINVAL;
    if (rate) {
        IOLockLock(gLock);
        gPlayer->setRate(rate);
        IOLockUnlock(gLock);
        return 0;
    }
    return ask(plan);
}

int mouseOpen(dev_t, int, int, struct proc *) { return 0; }
int mouseClose(dev_t, int, int, struct proc *)                     // the last close: whoever asked is gone, the button goes up
{
    IOLockLock(gLock);
    const bool on = gPlayer->playing() || gPlayer->down();
    IOLockUnlock(gLock);
    if (on) {
        mouse_log("the device was closed during a play: stopped, the button up");
        (void)ask({Plan::Halt, 0, 0, 0, 0, 0, 0, false});
    }
    return 0;
}

const struct cdevsw kDevice = {
    .d_open = mouseOpen, .d_close = mouseClose, .d_read = mouseRead, .d_write = mouseWrite, .d_ioctl = eno_ioctl, .d_stop = eno_stop,
    .d_reset = eno_reset, .d_ttys = nullptr, .d_select = eno_select, .d_mmap = eno_mmap, .d_strategy = eno_strat,
    .d_reserved_1 = nullptr, .d_reserved_2 = nullptr, .d_type = 0};

int mouseSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request)
{
    int changed = 0;
    int value = int(__atomic_load_n(&gThere, __ATOMIC_ACQUIRE));
    const int error = sysctl_io_number(request, value, sizeof value, &value, &changed);
    if (error || !changed) return error;
    if (value < 0 || value > 1) return EINVAL;
    if (value == 0) return ask({Plan::Halt, 0, 0, 0, 0, 0, 0, false});
    return 0;
}

// ---- the worker: the device first, then every report when it is due ----------------------------------------------------------------------

void worker(void *, wait_result_t)
{
    IOService *platform = IOService::getPlatform();
    if (!platform || !baldur_hid_ensure_ready()) {
        mouse_log("no IOHIDDevice to adopt: no pretended mouse");
        (void)thread_terminate(current_thread());
        return;
    }
    BaldurHidConfig cfg = {};
    cfg.transport = "USB";                  // so that nothing above the device tells it from a USB mouse; its name says what it is
    cfg.manufacturer = "UniXNU";
    cfg.product = "Pretended Mouse";
    cfg.vendorId = 0x082cu;                 // "BAL", as the pretended monitor's EDID
    cfg.productId = 0x007du;                // 125
    cfg.locationId = 0x4d4f5553u;           // 'MOUS'
    cfg.primaryUsagePage = 0x01u;
    cfg.primaryUsage = 0x02u;
    cfg.reportDescriptor = kDescriptor;
    cfg.reportDescriptorLen = sizeof kDescriptor;
    gDevice = baldur_hid_create_device(platform, &cfg);
    if (!gDevice) {
        mouse_log("the HID device could not be made: no pretended mouse");
        (void)thread_terminate(current_thread());
        return;
    }
    const int major = cdevsw_add(-1, &kDevice);
    void *node = major >= 0 ? devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0600, "baldurmouse") : nullptr;
    gOid.oid_parent = &sysctl__debug_children;
    gOid.oid_number = OID_AUTO;
    gOid.oid_kind = CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED | CTLFLAG_OID2;
    gOid.oid_name = "baldur_mouse";
    gOid.oid_handler = mouseSysctl;
    gOid.oid_fmt = "I";
    gOid.oid_descr = "BaldurMouse: 1 while the pretended mouse is there; 0 stops a play, the button up";
    gOid.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&gOid);
    __atomic_store_n(&gThere, node ? 1u : 0u, __ATOMIC_RELEASE);
    mouse_log("a pretended mouse is there (vendor %#x product %#x), /dev/baldurmouse %s, %u reports a second until told otherwise", cfg.vendorId, cfg.productId,
              node ? "ready" : "FAILED", gPlayer->getRate());
    for (;;) {
        IOLockLock(gLock);
        const bool playing = gPlayer->playing();
        const uint64_t due = playing ? gPlayer->due() : 0;
        IOLockUnlock(gLock);
        const uint64_t now = nowNs();
        if (!playing) {
            nap(now + 1000000000ull);                               // a command wakes it
            continue;
        }
        if (now < due) {
            nap(due);                                               // then look again: a stop may have come meanwhile
            continue;
        }
        Report r;
        uint64_t dueAt = 0;
        IOLockLock(gLock);
        const bool have = gPlayer->next(now, r, dueAt);
        const uint32_t seq = gPlayer->sequence();
        const bool ended = have && !gPlayer->playing();
        IOLockUnlock(gLock);
        if (have) handOver(r, dueAt, seq);
        if (ended) {
            IOLockLock(gLock);
            playEnded();
            IOLockUnlock(gLock);
        }
    }
}

}  // namespace

extern "C" void baldur_mouse_start(void)
{
    (void)PE_parse_boot_argn("baldur-mouse", &gMode, sizeof gMode);
    if (gMode != 1 || __atomic_exchange_n(&gStarted, 1u, __ATOMIC_ACQ_REL)) return;
    gLock = IOLockAlloc();
    gReader = IOLockAlloc();
    gPlayer = static_cast<Player *>(IOMallocAligned(sizeof(Player), 64));
    gRing = static_cast<Ring *>(IOMallocAligned(sizeof(Ring), 64));
    gReport = IOBufferMemoryDescriptor::withCapacity(kReportBytes, kIODirectionOut, false);
    if (!gLock || !gReader || !gPlayer || !gRing || !gReport) {
        mouse_log("no memory: no pretended mouse");
        return;
    }
    gPlayer->init();
    memset(static_cast<void *>(gRing), 0, sizeof(Ring));                 // an empty ring
    gReport->setLength(kReportBytes);
    thread_t thread = nullptr;
    const kern_return_t kr = kernel_thread_start(worker, nullptr, &thread);
    if (kr == KERN_SUCCESS) thread_deallocate(thread);
    mouse_log("worker start %d", kr);
}

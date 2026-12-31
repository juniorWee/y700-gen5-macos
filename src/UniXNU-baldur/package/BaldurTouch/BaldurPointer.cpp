// SPDX-License-Identifier: BSD-2-Clause-Patent
// A USB or Bluetooth mouse's movement handed on evenly (PointerSmooth.h says how and why; docs/baldur-mouse.md the measurements). Apple's IOHIDEventDriver
// reads a mouse's report and calls its own dispatchRelativePointerEvent, a virtual method. Every such driver on a USB or Bluetooth device gets a method
// table of its own here, Apple's with this one entry replaced: the movement is kept, and a thread hands on what has come due every 2 ms, with Apple's
// dispatchRelativePointerEventWithFixed. Everything else a mouse says (wheel, keys) goes its way untouched. A change of a button is handed on at once
// together with the rest. The tablet's own touch screen, pen and buttons are on other transports and never touched, nor is a mouse of 400 reports a second.
//
// macOS accelerates by the size of a single movement, so a report in four pieces would make the pointer slow. HIDPointerAccelerationMultiplier on the driver,
// Apple's own property for this, says how many pieces there are; every report then goes in that many, also with the smoothing switched off.
//
// There is no lock of its own around a mouse. A report is handled inside the gate of the device's work loop (IOHIDInterface::handleReportGated), and an event
// that is handed on needs the same gate for its readers: with a second lock the thread and a report waited for each other (round 230). So the thread takes that
// gate, and nothing else, for a turn at a mouse; a device whose reports should come outside it is left as it is.
//
//   baldur-pointer-smooth=N         how late a report may be, in ms, and the pointer still goes evenly: 1 to 12, 3 without the word; 0 = nothing of this is there
//   debug.baldur_pointer_smooth     the same while macOS runs, 0 = every report as it comes (everybody may change it, to compare by eye while dragging)
//   debug.baldur_pointer_seen       how far apart each mouse's reports came, in ms, as the driver got them; reading starts it anew
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#include <pexpert/pexpert.h>
#include <ptrauth.h>
#include <stdint.h>
#include <string.h>
#include <sys/errno.h>
#include <sys/sysctl.h>

#include "BaldurPointerAbi.h"           // generated: IOHIDEventDriver's method table in this kernel collection
#include "PointerSmooth.h"

namespace {
using namespace baldur_pointer;

#define pointer_log(format, ...) IOLog("BALDUR Pointer: " format "\n", ##__VA_ARGS__)

constexpr uint16_t kVtableDiversity = 0xcda1;
constexpr unsigned kMice = 16;
constexpr const char *kFaster = "HIDPointerAccelerationMultiplier";       // 16.16: what macOS multiplies a movement's size with before it looks up the acceleration

struct Mouse {
    IOService *service;                 // retained while here; nullptr: free
    IOWorkLoop *loop;                   // its gate guards the rest; retained with the service
    bool outside;                       // a report came outside the gate: every one goes as it comes
    Smooth smooth;
    uint32_t buttons;
    uint64_t lastSeen, lastHanded;
    uint32_t apart[32], reports, handed;
};

Mouse gMice[kMice];
IOLock *gTable;                         // who is in gMice, and the worker's sleep
bool gKicked;
uint32_t gSlackMs = kDefaultMs, gStarted;
uint64_t gVtable[BALDUR_POINTER_SLOTS];
uintptr_t gLive, gFixed;
struct sysctl_oid gOid, gSeenOid;

using Dispatch = void (*)(IOService *, uint64_t, int32_t, int32_t, uint32_t, IOOptionBits);

uint64_t microseconds(uint64_t ticks)
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(ticks, &ns);
    return ns / 1000;
}

void handOn(IOService *service, uint64_t at, int32_t x, int32_t y, uint32_t buttons, IOOptionBits options)      // in 1/256 count
{
    const Dispatch fixed = reinterpret_cast<Dispatch>(ptrauth_sign_unauthenticated(reinterpret_cast<void *>(gFixed), ptrauth_key_function_pointer, 0));
    fixed(service, at, int32_t(uint32_t(x) << 8), int32_t(uint32_t(y) << 8), buttons, options);
}

// A movement at once, but in the pieces the device has announced: the pointer goes as far as it would have. Then the buttons, where it has arrived.
void handOnPieces(Mouse &m, uint64_t at, int64_t x, int64_t y, unsigned pieces, uint32_t buttons, IOOptionBits options)
{
    if (at < m.lastHanded) at = m.lastHanded;                               // the time never goes back
    m.lastHanded = at;
    const int64_t ax = x < 0 ? -x : x, ay = y < 0 ? -y : y, fewest = (ax > ay ? ax : ay) / (32000 * kOne) + 1;       // 16.16 holds no more
    if (fewest > pieces) pieces = unsigned(fewest);
    const bool parts = slow(x / kOne, y / kOne, pieces);
    for (unsigned k = 0; k < pieces; ++k) {
        const int32_t px = int32_t(piece(x, k, pieces, parts)), py = int32_t(piece(y, k, pieces, parts));
        if (px || py) handOn(m.service, at, px, py, m.buttons, options), ++m.handed;
    }
    if (buttons != m.buttons) handOn(m.service, at, 0, 0, buttons, options), ++m.handed;
    m.buttons = buttons;
}

void wakeWorker()
{
    IOLockLock(gTable);
    gKicked = true;
    IOLockWakeup(gTable, &gKicked, true);
    IOLockUnlock(gTable);
}

// In the place of IOHIDEventService::dispatchRelativePointerEvent.
void relativePointer(IOService *self, uint64_t at, int32_t dx, int32_t dy, uint32_t buttons, IOOptionBits options)
{
    for (Mouse &m : gMice) {
        if (__atomic_load_n(&m.service, __ATOMIC_ACQUIRE) != self) continue;
        if (!m.loop->inGate() && !m.outside) {
            m.outside = true;
            pointer_log("a report outside the device's gate: this device stays as it is");
        }
        if (!m.outside) {
            const uint64_t now = mach_absolute_time(), us = microseconds(now);
            if (dx || dy) {
                const uint64_t gap = m.lastSeen ? us - m.lastSeen : 0;
                if (gap && gap < 60000) ++m.apart[gap / 1000 < 31 ? gap / 1000 : 31];
                m.lastSeen = us, ++m.reports;
            }
            const bool was = m.smooth.resting();
            int64_t x = 0, y = 0;
            unsigned pieces = 1;
            if (m.smooth.report(us, dx, dy, buttons != m.buttons, __atomic_load_n(&gSlackMs, __ATOMIC_RELAXED), x, y, pieces)) handOnPieces(m, at, x, y, pieces, buttons, options);
            if (m.smooth.resting() && !was) wakeWorker();
            return;
        }
        handOnPieces(m, at, int64_t(dx) * kOne, int64_t(dy) * kOne, m.smooth.parts(), buttons, options);
        return;
    }
    // Not (or no longer) one of ours: as Apple's own method does it.
    const Dispatch fixed = reinterpret_cast<Dispatch>(ptrauth_sign_unauthenticated(reinterpret_cast<void *>(gFixed), ptrauth_key_function_pointer, 0));
    fixed(self, at, int32_t(uint32_t(dx) << 16), int32_t(uint32_t(dy) << 16), buttons, options);
}

void nap(uint64_t until)                // precise, no leeway: as the pretended mouse's
{
    static int never;
    if (assert_wait_deadline_with_leeway(event_t(&never), THREAD_UNINT, TIMEOUT_URGENCY_SYS_CRITICAL, until, 0) == THREAD_WAITING)
        (void)thread_block(THREAD_CONTINUE_NULL);
}

enum {Quiet, Rests, Gone};
IOReturn turn(OSObject *, void *mouse, void *, void *, void *)          // the thread's turn at one mouse, in the gate of its work loop
{
    Mouse &m = *static_cast<Mouse *>(mouse);
    if (m.service->isInactive()) return Gone;
    if (!m.smooth.resting()) return Quiet;
    const uint64_t now = mach_absolute_time();
    int64_t x = 0, y = 0;
    if (m.smooth.tick(microseconds(now), __atomic_load_n(&gSlackMs, __ATOMIC_RELAXED), x, y)) handOnPieces(m, now, x, y, 1, m.buttons, 0);
    return m.smooth.resting() ? Rests : Quiet;
}

void worker(void *, wait_result_t)
{
    uint64_t next = 0;
    for (;;) {
        uint32_t step = 0;                                                  // us, of the quickest mouse that moves
        for (Mouse &m : gMice) {
            if (!__atomic_load_n(&m.service, __ATOMIC_ACQUIRE)) continue;
            const int state = m.loop->runAction(turn, m.service, &m);
            if (state == Rests && (!step || m.smooth.stepUs() < step)) step = m.smooth.stepUs();
            if (state != Gone) continue;
            IOService *const gone = m.service;                               // only this thread frees a place
            IOWorkLoop *const loop = m.loop;
            __atomic_store_n(&m.service, static_cast<IOService *>(nullptr), __ATOMIC_RELEASE);
            pointer_log("a mouse is gone");
            gone->release();
            loop->release();
        }
        if (step) {
            uint64_t tick = 0;
            nanoseconds_to_absolutetime(step * 1000ull, &tick);
            const uint64_t now = mach_absolute_time();
            next = next + tick > now ? next + tick : now + tick;            // an even grid while movement comes
            if (next > now + tick) next = now + tick;
            nap(next);
            continue;
        }
        IOLockLock(gTable);
        while (!gKicked) (void)IOLockSleep(gTable, &gKicked, THREAD_UNINT);
        gKicked = false;
        IOLockUnlock(gTable);
    }
}

bool textIs(IOService *service, const char *key, const char *want)
{
    OSObject *value = service->copyProperty(key);
    OSString *text = OSDynamicCast(OSString, value);
    const bool is = text && text->isEqualTo(want);
    OSSafeReleaseNULL(value);
    return is;
}

bool appeared(void *, void *, IOService *service, IONotifier *)
{
    if (strcmp(service->getMetaClass()->getClassName(), "IOHIDEventDriver")) return true;      // that very class: others have a table of their own
    if (!textIs(service, "Transport", "USB") && !textIs(service, "Transport", "Bluetooth") && !textIs(service, "Transport", "Bluetooth Low Energy")) return true;
    void **const place = reinterpret_cast<void **>(service);
    if (reinterpret_cast<uintptr_t>(ptrauth_strip(*place, ptrauth_key_cxx_vtable_pointer)) != gLive) return true;
    IOWorkLoop *const loop = service->getWorkLoop();
    if (!loop) return true;
    uint32_t interval = kUsualUs;
    OSObject *says = service->copyProperty("ReportInterval"), *faster = service->copyProperty(kFaster);
    if (const OSNumber *number = OSDynamicCast(OSNumber, says)) interval = number->unsigned32BitValue();
    OSSafeReleaseNULL(says);
    const bool own = faster != nullptr;
    OSSafeReleaseNULL(faster);
    if (own || !interval || interval <= kFastUs) {
        pointer_log("an input device of a report every %u us%s: stays as it is", interval, own ? " with a multiplier of its own" : "");
        return true;
    }
    IOLockLock(gTable);
    Mouse *m = nullptr;
    for (Mouse &one : gMice)
        if (!__atomic_load_n(&one.service, __ATOMIC_ACQUIRE)) { m = &one; break; }
    if (m) {
        loop->retain();
        m->loop = loop, m->outside = false;
        m->smooth.init(interval);
        service->setProperty(kFaster, uint64_t(m->smooth.parts()) << 16, 32);       // before anybody opens it
        m->buttons = 0, m->lastSeen = m->lastHanded = 0, m->reports = m->handed = 0;
        memset(m->apart, 0, sizeof m->apart);
        service->retain();
        __atomic_store_n(&m->service, service, __ATOMIC_RELEASE);
        void *const table = ptrauth_sign_unauthenticated(static_cast<void *>(gVtable), ptrauth_key_cxx_vtable_pointer, ptrauth_blend_discriminator(place, kVtableDiversity));
        __atomic_store_n(place, table, __ATOMIC_SEQ_CST);
    }
    IOLockUnlock(gTable);
    pointer_log("%s", m ? "a USB or Bluetooth input device: its movement is handed on evenly" : "more devices than places: this one stays as it is");
    return true;
}
bool vanished(void *, void *, IOService *, IONotifier *)       // the worker looks who it was
{
    wakeWorker();
    return true;
}

bool adopt()
{
    const OSSymbol *name = OSSymbol::withCString("IOHIDEventDriver");
    const OSMetaClass *meta = name ? OSMetaClass::getMetaClassWithName(name) : nullptr;
    OSSafeReleaseNULL(name);
    if (!meta) return pointer_log("no IOHIDEventDriver: mice stay as they are"), false;
    const uintptr_t slide = reinterpret_cast<uintptr_t>(meta) - BALDUR_POINTER_METACLASS;
    gLive = BALDUR_POINTER_VTABLE + slide;
    gFixed = BALDUR_POINTER_FIXED + slide;
    if ((slide & 0x3fff) || gLive >> 48 != 0xffff || gFixed >> 48 != 0xffff || (gLive & 7) || (gFixed & 3))
        return pointer_log("IOHIDEventDriver is not the expected build: mice stay as they are"), false;
    uint64_t *const from = reinterpret_cast<uint64_t *>(gLive);
    const auto target = [&](unsigned slot) { return reinterpret_cast<uintptr_t>(ptrauth_strip(reinterpret_cast<void *>(from[slot]), ptrauth_key_function_pointer)); };
    for (unsigned i = 0; i < BALDUR_POINTER_SLOTS; ++i)
        if (target(i) >> 48 != 0xffff || (target(i) & 3)) return pointer_log("method %u is not code: mice stay as they are", i), false;
    if (target(BALDUR_POINTER_SLOT) != BALDUR_POINTER_METHOD + slide) return pointer_log("the method is another one: mice stay as they are"), false;
    for (unsigned i = 0; i < BALDUR_POINTER_SLOTS; ++i)         // each entry is signed for the place it stands in
        gVtable[i] = reinterpret_cast<uint64_t>(ptrauth_auth_and_resign(reinterpret_cast<void *>(from[i]), ptrauth_key_function_pointer,
            ptrauth_blend_discriminator(&from[i], baldur_pointer_slot[i]), ptrauth_key_function_pointer, ptrauth_blend_discriminator(&gVtable[i], baldur_pointer_slot[i])));
    gVtable[BALDUR_POINTER_SLOT] = reinterpret_cast<uint64_t>(ptrauth_sign_unauthenticated(
        ptrauth_strip(reinterpret_cast<void *>(&relativePointer), ptrauth_key_function_pointer), ptrauth_key_function_pointer,
        ptrauth_blend_discriminator(&gVtable[BALDUR_POINTER_SLOT], baldur_pointer_slot[BALDUR_POINTER_SLOT])));
    return true;
}

int smoothSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request)
{
    int changed = 0;
    uint32_t value = gSlackMs;
    const int error = sysctl_io_number(request, value, sizeof value, &value, &changed);
    if (error || !changed) return error;
    if (value > kMostMs) return EINVAL;
    __atomic_store_n(&gSlackMs, value, __ATOMIC_RELAXED);
    return 0;
}
int seenSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request)
{
    static char text[1024];             // one reader at a time: under gTable
    int at = 0;
    IOLockLock(gTable);
    for (Mouse &m : gMice) {
        if (!m.service || !m.reports) continue;
        at += scnprintf(text + at, sizeof text - at, "%s%u reports, handed on %u times, interval %u us; ms apart", at ? "\n" : "", m.reports, m.handed, m.smooth.intervalUs());
        for (unsigned i = 0; i < 32; ++i)
            if (m.apart[i]) at += scnprintf(text + at, sizeof text - at, " %u:%u", i, m.apart[i]);
        if (request->oldptr) memset(m.apart, 0, sizeof m.apart), m.reports = m.handed = 0;
    }
    if (!at) at = scnprintf(text, sizeof text, "no mouse moved");
    char *copy = static_cast<char *>(IOMallocData(size_t(at) + 1));
    if (copy) memcpy(copy, text, size_t(at) + 1);
    IOLockUnlock(gTable);
    if (!copy) return ENOMEM;
    const int error = SYSCTL_OUT(request, copy, size_t(at) + 1);
    IOFreeData(copy, size_t(at) + 1);
    return error;
}

}  // namespace

extern "C" void baldur_pointer_start(void)
{
    uint32_t most = kDefaultMs;
    (void)PE_parse_boot_argn("baldur-pointer-smooth", &most, sizeof most);
    if (!most || most > kMostMs || __atomic_exchange_n(&gStarted, 1u, __ATOMIC_ACQ_REL)) return;
    gSlackMs = most;
    gTable = IOLockAlloc();
    if (!gTable) return pointer_log("no memory: mice stay as they are");
    if (!adopt()) return;
    thread_t thread = nullptr;
    if (kernel_thread_start(worker, nullptr, &thread) != KERN_SUCCESS) return pointer_log("no thread: mice stay as they are");
    thread_deallocate(thread);
    gOid.oid_parent = &sysctl__debug_children;
    gOid.oid_number = OID_AUTO;
    gOid.oid_kind = CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED | CTLFLAG_OID2;
    gOid.oid_name = "baldur_pointer_smooth";
    gOid.oid_handler = smoothSysctl;
    gOid.oid_fmt = "IU";
    gOid.oid_descr = "BaldurPointer: how many ms late a mouse's report may be and the pointer still goes evenly, 0 to 12; 0: every report as it comes";
    gOid.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&gOid);
    gSeenOid.oid_parent = &sysctl__debug_children;
    gSeenOid.oid_number = OID_AUTO;
    gSeenOid.oid_kind = CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_OID2;
    gSeenOid.oid_name = "baldur_pointer_seen";
    gSeenOid.oid_handler = seenSysctl;
    gSeenOid.oid_fmt = "A";
    gSeenOid.oid_descr = "BaldurPointer: how far apart each mouse's reports came, in ms";
    gSeenOid.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&gSeenOid);
    const OSSymbol *const both[] = {gIOFirstPublishNotification, gIOTerminatedNotification};
    for (const OSSymbol *when : both) {
        OSDictionary *match = IOService::serviceMatching("IOHIDEventDriver");
        if (!match) continue;
        (void)IOService::addMatchingNotification(when, match, when == gIOFirstPublishNotification ? appeared : vanished, nullptr, nullptr, 0);
        match->release();
    }
    pointer_log("on: a mouse's movement is played out evenly, reports may be %u ms late", gSlackMs);
}

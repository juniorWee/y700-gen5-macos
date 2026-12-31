// SPDX-License-Identifier: BSD-2-Clause-Patent
// macOS's own USB stack on the controller: a provider with the xHCI registers and its interrupts, and on it Apple's AppleUSBXHCI, taken from
// the running kernel's kext with four methods replaced. IOUSBHostFamily, AppleUSBHub, IOUSBHostHIDDevice and IOUSBMassStorageDriver do the
// rest as on a Mac. From UniXNU-sheng (QcomDwc3Nub, QcomDwc3Xhci) through UniXNU-iceland (IcelandXhciHost.cpp of mzakamin-hub: the two
// interrupters without a line); the run-time adoption is tb322fc-unixnu-macos's (Tb322fcXhciHost.cpp).
// Its static constructors run only when a host is started (scripts/build-baldur-usb.py): with baldur-usb=0 no class of this file exists.
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOInterrupts.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <kern/clock.h>
#include <kern/thread_call.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSMetaClass.h>
#include <libkern/c++/OSSymbol.h>
#include <mach/kmod.h>
#include <machine/machine_routines.h>
#include <ptrauth.h>
#include <string.h>
#include <sys/sysctl.h>

#include "BaldurUsbAbi.h"           // generated: Apple's class layout in this kernel collection
#include "BaldurUsbBoard.h"
#include "BaldurUsbHost.h"
#include "BaldurUsbIo.h"

extern "C" {
IOReturn armcpu_spi_attach(uint32_t intid, bool edge, void (*handler)(void *), void *context, uint32_t *readback, uint64_t *router);
IOReturn armcpu_spi_mask(uint32_t intid, bool masked);
boolean_t ml_set_interrupts_enabled(boolean_t enable);
void baldur_usb_static_init(void) __asm__("__GLOBAL__sub_I_BaldurUsbHost.cpp");
}
extern kmod_info_t g_kernel_kmod_info;

// The controller as Apple's driver sees it. AppleUSBXHCI wants three interrupters: commands and ports, transfers, isochronous transfers.
// The chip wires only the first one to the interrupt controller. The other two are served after it and by a timer.
class BaldurUsbNub : public IOService {
    OSDeclareDefaultStructors(BaldurUsbNub)

    struct Source {
        IOInterruptAction action;
        OSObject *target;
        void *refcon;
        bool enabled;               // set last and cleared first: who sees it set sees the rest
    };
    static constexpr int kSources = 3;
    Source sources_[kSources];
    static bool known(int source) {return source >= 0 && source < kSources;}
    bool on(int source) const {return __atomic_load_n(&sources_[source].enabled, __ATOMIC_ACQUIRE);}
    void turn(int source, bool on)
    {
        __atomic_store_n(&sources_[source].enabled, on, __ATOMIC_SEQ_CST);
        if (source == 0) (void)armcpu_spi_mask(kIntid, !wantsLine());
    }

public:
    bool wantsLine() const {return on(0) && sources_[0].action;}
    bool serveLine();               // interrupt context: false when nobody wants the interrupt
    void serveOthers();             // interrupts off
    IOReturn getInterruptType(int source, int *type) override;
    IOReturn registerInterrupt(int source, OSObject *target, IOInterruptAction handler, void *refcon) override;
    IOReturn unregisterInterrupt(int source) override;
    IOReturn enableInterrupt(int source) override;
    IOReturn disableInterrupt(int source) override;
};
OSDefineMetaClassAndStructors(BaldurUsbNub, IOService)

namespace {

inline void fence() {__asm__ volatile("dmb ish" ::: "memory");}

BaldurUsbNub *volatile gActive;     // whom the line and the timer serve
BaldurUsbNub *gNub;
IOService *gHost;
volatile uint32_t gInterrupts, gStray, gServed, gPolls;
volatile uint32_t gLineBusy, gOthersBusy;
bool gLineAttached;

// ---------------------------------------------------------------- the interrupters without a line

// How often the timer looks. A mouse's reports come on the second interrupter, so this is how late a report can be. With 4 ms (4.5 in practice, logs 195 to
// 208) the reports of a mouse at 125 a second reached macOS up to a quarter of a 60 Hz monitor's refresh too late, each by another amount: a dragged window
// moved in uneven steps although no picture was missing (log 208). So 1 ms while something comes and for a tenth of a second after it, then 4, and 20 after a quarter.
constexpr uint32_t kBusyMs = 4, kIdleMs = 20, kBusyForMs = 250, kComingForMs = 100;
volatile uint32_t gLookMs = 1;      // sysctl debug.baldur_usb_look_ms, 1 to 4: everybody may change it, to compare by eye while dragging
uint64_t gComingUntil;
struct sysctl_oid gLookOid;
// How evenly transfers come, for a mouse whose pointer jerks: how far apart two looks were that found one, in ms (the last field: 31 and more, up to 60), and
// how late the timer itself was. sysctl debug.baldur_usb_look_seen; reading it starts it anew. The timer writes; a lost count while it is read does no harm.
uint32_t gApart[32], gLateBy[8];    // gLateBy: under 0.25 ms, 0.5, 1, 2, 4, 8, 16, more
uint64_t gFoundAt, gDue;
struct sysctl_oid gSeenOid;
thread_call_t gTimer;
Window gRegs;
uint32_t gRuntime;                  // RTSOFF
bool gMfindexTimeout;
uint32_t gInterruptsSeen;
uint64_t gBusyUntil;

// On TB323FU a completed MFINDEX read took 787 us and tripped XNU's 500 us
// MMIO panic. Only the first 32-bit runtime register needs the extra time.
constexpr uint32_t kMfindexOffset = 0x1000;
constexpr uint32_t kMfindexReadUs = 1000;

void setMfindexTimeout()
{
    if (gRuntime != kMfindexOffset || gMfindexTimeout) return;
    const int error = ml_io_increase_timeouts_phys(kCorePa + kMfindexOffset, sizeof(uint32_t), kMfindexReadUs, 0);
    if (error) {
        usb_log("MFINDEX read timeout registration failed (%d)", error);
        return;
    }
    gMfindexTimeout = true;
    usb_log("MFINDEX read timeout %u us", kMfindexReadUs);
}

void resetMfindexTimeout()
{
    if (!gMfindexTimeout) return;
    const int error = ml_io_reset_timeouts_phys(kCorePa + kMfindexOffset, sizeof(uint32_t));
    if (error) usb_log("MFINDEX read timeout removal failed (%d)", error);
    else gMfindexTimeout = false;
}

void armTimer(uint32_t ms)
{
    uint64_t deadline;
    if (!gTimer) return;
    clock_interval_to_deadline(ms, kMillisecondScale, &deadline);
    gDue = deadline;
    thread_call_enter_delayed(gTimer, deadline);
}

void count(bool found)
{
    const uint64_t at = mach_absolute_time();
    uint64_t late = 0;
    if (gDue && at > gDue) absolutetime_to_nanoseconds(at - gDue, &late);
    unsigned field = 0;
    for (uint64_t limit = 250000; field < 7 && late >= limit; limit *= 2) ++field;
    ++gLateBy[field];
    if (!found) return;
    uint64_t apart = 0;
    if (gFoundAt) absolutetime_to_nanoseconds(at - gFoundAt, &apart);
    gFoundAt = at;
    if (apart && apart < 60000000) ++gApart[apart / 1000000 < 31 ? apart / 1000000 : 31];
}

void timer(thread_call_param_t, thread_call_param_t)
{
    BaldurUsbNub *nub = gActive;
    if (!nub) return;
    gPolls = gPolls + 1;
    const uint32_t interrupts = gInterrupts;
    const bool pending = gRuntime && ((gRegs.get(gRuntime + 0x40) | gRegs.get(gRuntime + 0x60)) & 1u);     // IMAN of interrupters 1 and 2
    if (pending || interrupts != gInterruptsSeen) clock_interval_to_deadline(kBusyForMs, kMillisecondScale, &gBusyUntil);
    count(pending);
    if (pending) clock_interval_to_deadline(kComingForMs, kMillisecondScale, &gComingUntil);
    gInterruptsSeen = interrupts;
    const boolean_t before = ml_set_interrupts_enabled(FALSE);
    nub->serveOthers();
    ml_set_interrupts_enabled(before);
    const uint64_t now = mach_absolute_time();
    armTimer(now < gComingUntil ? __atomic_load_n(&gLookMs, __ATOMIC_RELAXED) : now < gBusyUntil ? kBusyMs : kIdleMs);
}

int lookSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request)
{
    int changed = 0;
    uint32_t wanted = gLookMs;
    const int error = sysctl_io_number(request, wanted, sizeof wanted, &wanted, &changed);
    if (error || !changed) return error;
    if (wanted < 1 || wanted > kBusyMs) return EINVAL;
    __atomic_store_n(&gLookMs, wanted, __ATOMIC_RELAXED);
    return 0;
}
int seenSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request)
{
    char text[480];
    int at = 0;
    for (unsigned i = 0; i < 32; ++i)
        if (gApart[i]) at += snprintf(text + at, sizeof text - at, "%u:%u ", i, gApart[i]);
    at += snprintf(text + at, sizeof text - at, "late");
    for (unsigned i = 0; i < 8; ++i) at += snprintf(text + at, sizeof text - at, " %u", gLateBy[i]);
    const int error = SYSCTL_OUT(request, text, at + 1);
    if (!error && request->oldptr) memset(gApart, 0, sizeof gApart), memset(gLateBy, 0, sizeof gLateBy);
    return error;
}
void registerLook()                 // once: the entry stays, also when the host is gone
{
    static bool done;
    if (done) return;
    done = true;
    gLookOid.oid_parent = &sysctl__debug_children;
    gLookOid.oid_number = OID_AUTO;
    gLookOid.oid_kind = CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED | CTLFLAG_OID2;
    gLookOid.oid_name = "baldur_usb_look_ms";
    gLookOid.oid_handler = lookSysctl;
    gLookOid.oid_fmt = "IU";
    gLookOid.oid_descr = "BaldurUsb: ms between two looks for transfers while some come, 1 to 4";
    gLookOid.oid_version = SYSCTL_OID_VERSION;
    sysctl_register_oid(&gLookOid);
    gSeenOid = gLookOid;
    gSeenOid.oid_link = {};
    gSeenOid.oid_number = OID_AUTO;
    gSeenOid.oid_kind = CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED | CTLFLAG_OID2;
    gSeenOid.oid_name = "baldur_usb_look_seen";
    gSeenOid.oid_handler = seenSysctl;
    gSeenOid.oid_fmt = "A";
    gSeenOid.oid_descr = "BaldurUsb: ms between two looks that found a transfer, and how late the looks were";
    sysctl_register_oid(&gSeenOid);
}

void line(void *)
{
    __atomic_store_n(&gLineBusy, 1u, __ATOMIC_SEQ_CST);
    BaldurUsbNub *nub = gActive;
    gInterrupts = gInterrupts + 1;
    if (!nub || !nub->serveLine()) {
        gStray = gStray + 1;
        (void)armcpu_spi_mask(kIntid, true);
        __asm__ volatile("dsb sy" ::: "memory");
        if (nub && nub->wantsLine()) (void)armcpu_spi_mask(kIntid, false);      // switched on by another CPU just now
    }
    __atomic_store_n(&gLineBusy, 0u, __ATOMIC_RELEASE);
}

void waitWhile(const volatile uint32_t *busy)       // a handler on another CPU finishes first
{
    for (uint32_t i = 0; i < 100000 && __atomic_load_n(busy, __ATOMIC_ACQUIRE); ++i) IODelay(1);
}

// ---------------------------------------------------------------- Apple's class with four methods of ours

constexpr uint16_t kVtablePointerDiversity = 0xcda1;
const OSMetaClass *gHostMeta;
uint64_t gVtable[BALDUR_XHCI_SLOTS];
uintptr_t gConstructor, gSlide;

const OSMetaClass *hostMetaClass(const void *) {return gHostMeta;}

// Without Apple's Type-C hardware an idle controller would fall into a state from which nothing wakes it.
unsigned long hostPowerState(const void *) {return 3;}

// The controller wants a 64-bit register as two halves: read low first, written high first.
uint64_t hostRead64(void *, uint64_t base, uint32_t offset)
{
    const uint64_t low = ld32(static_cast<uintptr_t>(base) + offset);
    return low | static_cast<uint64_t>(ld32(static_cast<uintptr_t>(base) + offset + 4)) << 32;
}
void hostWrite64(void *, uint64_t base, uint32_t offset, uint64_t value)
{
    st32(static_cast<uintptr_t>(base) + offset + 4, static_cast<uint32_t>(value >> 32));
    st32(static_cast<uintptr_t>(base) + offset, static_cast<uint32_t>(value));
}

class HostMetaClass final : public OSMetaClass {
public:
    static void *operator new(size_t, void *at) noexcept {return at;}
    HostMetaClass(const OSMetaClass *superClass) : OSMetaClass("BaldurUsbHost", superClass, BALDUR_XHCI_INSTANCE_SIZE) {}
    OSObject *alloc() const override
    {
        void *memory = OSObject::operator new(BALDUR_XHCI_INSTANCE_SIZE);
        if (!memory) return nullptr;
        memset(memory, 0, BALDUR_XHCI_INSTANCE_SIZE);
        using Constructor = void (*)(void *, const OSMetaClass *);
        reinterpret_cast<Constructor>(ptrauth_sign_unauthenticated(reinterpret_cast<void *>(gConstructor), ptrauth_key_function_pointer, 0))(
            memory, gHostMeta);
        void *vtable = ptrauth_sign_unauthenticated(static_cast<void *>(gVtable), ptrauth_key_cxx_vtable_pointer,
                                                    ptrauth_blend_discriminator(memory, kVtablePointerDiversity));
        memcpy(memory, &vtable, sizeof vtable);
        return static_cast<OSObject *>(memory);
    }
};
alignas(HostMetaClass) unsigned char gHostMetaStorage[sizeof(HostMetaClass)];

bool kernelAddress(uintptr_t at, unsigned align) {return at >> 48 == 0xffff && !(at & (align - 1));}

const OSMetaClass *classNamed(const char *name)
{
    const OSSymbol *symbol = OSSymbol::withCString(name);
    const OSMetaClass *meta = symbol ? OSMetaClass::getMetaClassWithName(symbol) : nullptr;
    if (symbol) symbol->release();
    return meta;
}

void replaceMethod(unsigned slot, void *function)
{
    gVtable[slot] = reinterpret_cast<uint64_t>(ptrauth_sign_unauthenticated(ptrauth_strip(function, ptrauth_key_function_pointer),
        ptrauth_key_function_pointer, ptrauth_blend_discriminator(&gVtable[slot], baldur_xhci_slot[slot])));
}

int gAdopted;                       // 1 done, below 0 the step that failed, for good

int adopt()
{
    if (gAdopted) return gAdopted;
    const OSReturn loaded = OSKextLoadKextWithIdentifier("com.apple.driver.usb.AppleUSBXHCI");
    const OSMetaClass *base = classNamed("AppleUSBXHCI");
    if (!base) {
        usb_log("AppleUSBXHCI is not in this kernel (%#x)", loaded);
        return gAdopted = -1;
    }
    gSlide = reinterpret_cast<uintptr_t>(base) - BALDUR_XHCI_METACLASS;
    const uintptr_t live = BALDUR_XHCI_VTABLE + gSlide;
    gConstructor = BALDUR_XHCI_CONSTRUCTOR + gSlide;
    if (base->getClassSize() != BALDUR_XHCI_INSTANCE_SIZE || (gSlide & 0x3fff) || !kernelAddress(live, 8) || !kernelAddress(gConstructor, 4)) {
        usb_log("AppleUSBXHCI is not the expected build: size %#x, moved by %#lx", base->getClassSize(), static_cast<unsigned long>(gSlide));
        return gAdopted = -2;
    }
    uint64_t *const from = reinterpret_cast<uint64_t *>(live);
    for (unsigned i = 0; i < BALDUR_XHCI_SLOTS; ++i) {
        if (!kernelAddress(reinterpret_cast<uintptr_t>(ptrauth_strip(reinterpret_cast<void *>(from[i]), ptrauth_key_function_pointer)), 4)) {
            usb_log("AppleUSBXHCI: method %u is not code (%#llx)", i, static_cast<unsigned long long>(from[i]));
            return gAdopted = -3;
        }
    }
    for (unsigned i = 0; i < BALDUR_XHCI_SLOTS; ++i) {      // each entry is signed for the place it stands in
        gVtable[i] = reinterpret_cast<uint64_t>(ptrauth_auth_and_resign(reinterpret_cast<void *>(from[i]), ptrauth_key_function_pointer,
            ptrauth_blend_discriminator(&from[i], baldur_xhci_slot[i]), ptrauth_key_function_pointer,
            ptrauth_blend_discriminator(&gVtable[i], baldur_xhci_slot[i])));
    }
    replaceMethod(BALDUR_XHCI_SLOT_METACLASS, reinterpret_cast<void *>(&hostMetaClass));
    replaceMethod(BALDUR_XHCI_SLOT_POWER_STATE, reinterpret_cast<void *>(&hostPowerState));
    replaceMethod(BALDUR_XHCI_SLOT_READ64, reinterpret_cast<void *>(&hostRead64));
    replaceMethod(BALDUR_XHCI_SLOT_WRITE64, reinterpret_cast<void *>(&hostWrite64));
    void *module = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!module) return gAdopted = -4;
    baldur_usb_static_init();       // BaldurUsbNub's class
    gHostMeta = new (gHostMetaStorage) HostMetaClass(base);
    const OSReturn registered = OSMetaClass::postModLoad(module);
    if (registered != kOSReturnSuccess) {
        usb_log("the driver's classes are not accepted (%#x)", registered);
        return gAdopted = -5;
    }
    usb_log("AppleUSBXHCI adopted: %u methods, size %#x, moved by %#lx", BALDUR_XHCI_SLOTS, BALDUR_XHCI_INSTANCE_SIZE,
            static_cast<unsigned long>(gSlide));
    return gAdopted = 1;
}

// ---------------------------------------------------------------- ports stay at full power

// Apple's ports rest in link state U3 as soon as nothing holds them up; on this controller the first transfer after that never ends. Apple's
// own way to hold a port is a floor for its power state (AppleUSBHostPort::setPowerFloor), so each new port, on hubs too, gets the top one.
constexpr unsigned kMostPorts = 64;
IOLock *gPortLock;
IOService *gNewPorts[kMostPorts];
unsigned gNewPortCount, gFlooredPorts;
IONotifier *gPortNotifier;

bool portAppeared(void *, void *, IOService *port, IONotifier *)       // another thread's: only noted here
{
    IOLockLock(gPortLock);
    if (gNewPortCount < kMostPorts) {
        port->retain();
        gNewPorts[gNewPortCount++] = port;
        IOLockWakeup(gPortLock, &gNewPortCount, true);
    }
    IOLockUnlock(gPortLock);
    return true;
}

void floorPort(IOService *port)
{
    const uintptr_t vtable = reinterpret_cast<uintptr_t>(ptrauth_strip(*reinterpret_cast<void *const *>(port), ptrauth_key_cxx_vtable_pointer));
    void *const method = reinterpret_cast<void *const *>(vtable)[BALDUR_PORT_SLOT_POWER_FLOOR];
    void *const expected = reinterpret_cast<void *>(BALDUR_PORT_POWER_FLOOR + gSlide);
    if (ptrauth_strip(method, ptrauth_key_function_pointer) != expected) {
        usb_log("port %s has an unknown power floor method, left alone", port->getName());
        return;
    }
    using SetPowerFloor = IOReturn (*)(IOService *, unsigned long);
    const SetPowerFloor setPowerFloor = reinterpret_cast<SetPowerFloor>(ptrauth_sign_unauthenticated(expected, ptrauth_key_function_pointer, 0));
    const uint32_t before = port->getPowerState();
    const IOReturn result = setPowerFloor(port, 3);
    if (++gFlooredPorts <= 40) {
        usb_log("port %s@%s stays at full power (state %u -> %u, %#x)", port->getName(), port->getLocation() ? port->getLocation() : "?", before,
                port->getPowerState(), result);
    }
}

bool watchPorts()
{
    if (gPortNotifier) return true;
    if (!gPortLock && !(gPortLock = IOLockAlloc())) return false;
    const OSMetaClass *meta = classNamed("AppleUSBHostPort");
    if (!meta || reinterpret_cast<uintptr_t>(meta) - BALDUR_PORT_METACLASS != gSlide) {
        usb_log("AppleUSBHostPort is not the expected build");
        return false;
    }
    OSDictionary *match = IOService::serviceMatching("AppleUSBHostPort");
    if (match) {
        gPortNotifier = IOService::addMatchingNotification(gIOFirstPublishNotification, match, portAppeared, nullptr, nullptr, 0);
        match->release();
    }
    return gPortNotifier != nullptr;
}

// ---------------------------------------------------------------- what macOS made of it

template <typename Each>
unsigned forEachService(const char *name, Each each)
{
    unsigned count = 0;
    OSDictionary *match = IOService::serviceMatching(name);
    OSIterator *services = match ? IOService::getMatchingServices(match) : nullptr;
    while (OSObject *object = services ? services->getNextObject() : nullptr) {
        if (IOService *service = OSDynamicCast(IOService, object)) {
            ++count;
            each(service);
        }
    }
    OSSafeReleaseNULL(services);
    OSSafeReleaseNULL(match);
    return count;
}

unsigned number(IOService *service, const char *key)
{
    OSObject *value = service->copyProperty(key);
    OSNumber *as = OSDynamicCast(OSNumber, value);
    const unsigned result = as ? as->unsigned32BitValue() : 0;
    OSSafeReleaseNULL(value);
    return result;
}

}  // namespace

// ---------------------------------------------------------------- the provider's interrupts

bool BaldurUsbNub::serveLine()
{
    if (!wantsLine()) return false;
    const Source first = sources_[0];
    first.action(first.target, first.refcon, this, 0);      // masks the line until its work loop has emptied the event ring
    serveOthers();
    return true;
}

void BaldurUsbNub::serveOthers()
{
    if (__atomic_exchange_n(&gOthersBusy, 1u, __ATOMIC_SEQ_CST)) return;    // another CPU does it
    for (int i = 1; i < kSources; ++i) {
        if (!on(i)) continue;
        const Source source = sources_[i];
        gServed = gServed + 1;
        source.action(source.target, source.refcon, this, i);
    }
    __atomic_store_n(&gOthersBusy, 0u, __ATOMIC_RELEASE);
}

IOReturn BaldurUsbNub::getInterruptType(int source, int *type)
{
    if (!known(source) || !type) return kIOReturnNoInterrupt;
    *type = source == 0 ? kIOInterruptTypeLevel : kIOInterruptTypeEdge;
    return kIOReturnSuccess;
}

IOReturn BaldurUsbNub::registerInterrupt(int source, OSObject *target, IOInterruptAction handler, void *refcon)
{
    if (!known(source) || !handler) return kIOReturnNoInterrupt;
    Source &s = sources_[source];
    if (s.action) return kIOReturnNoResources;
    s = {handler, target, refcon, false};
    if (source == 0 && !gLineAttached) {
        uint32_t readback = 0;
        const IOReturn attached = armcpu_spi_attach(kIntid, false, line, nullptr, &readback, nullptr);
        if (attached != kIOReturnSuccess) {
            usb_log("interrupt %u is not available (%#x)", kIntid, attached);
            s.action = nullptr;
            return kIOReturnNoResources;
        }
        gLineAttached = true;       // for good, the interrupt driver has no way back; masked while nobody wants it
        usb_log("interrupt %u attached (%#x)", kIntid, readback);
    }
    if (source == 0) turn(0, false);
    return kIOReturnSuccess;
}

IOReturn BaldurUsbNub::unregisterInterrupt(int source)
{
    if (!known(source)) return kIOReturnNoInterrupt;
    turn(source, false);
    __asm__ volatile("dsb sy" ::: "memory");
    waitWhile(source == 0 ? &gLineBusy : &gOthersBusy);
    sources_[source] = {};
    fence();
    return kIOReturnSuccess;
}

IOReturn BaldurUsbNub::enableInterrupt(int source)
{
    if (!known(source) || !sources_[source].action) return kIOReturnNoInterrupt;
    turn(source, true);
    return kIOReturnSuccess;
}

IOReturn BaldurUsbNub::disableInterrupt(int source)
{
    if (!known(source)) return kIOReturnNoInterrupt;
    turn(source, false);
    return kIOReturnSuccess;
}

// ---------------------------------------------------------------- for BaldurUsb.cpp

extern "C" int baldur_usb_host_enter(void)
{
    if (gNub) return -10;
    const int adopted = adopt();
    if (adopted < 0) return adopted;
    if (!watchPorts()) usb_log("ports will not be held at full power: a device may stop answering after it was found");
    if (!gRegs.open(kCorePa, kXhciBytes)) return -11;
    const uint32_t runtime = gRegs.get(0x18) & ~0x1fu;
    gRuntime = runtime && runtime <= kXhciBytes - 0x80 ? runtime : 0;
    if (!gTimer) gTimer = thread_call_allocate(timer, nullptr);
    if (!gTimer) return -12;
    registerLook();

    int step = 0;
    IOService *platform = IOService::getPlatform();
    BaldurUsbNub *nub = OSTypeAlloc(BaldurUsbNub);
    IODeviceMemory *registers = IODeviceMemory::withRange(kCorePa, kXhciBytes);
    const OSObject *list[] = {registers};
    OSArray *memory = registers ? OSArray::withObjects(list, 1) : nullptr;
    const uint32_t zero = 0;
    OSData *bus = OSData::withBytes(&zero, sizeof zero);
    bool attached = false;
    if (!platform || !nub || !nub->init() || !memory || !bus) {
        step = -13;
    } else {
        nub->setDeviceMemory(memory);
        nub->setName("usb-host0");
        nub->setProperty("bus-number", bus);
        attached = nub->attach(platform);
        if (!attached) step = -14;
    }
    if (!step) {
        setMfindexTimeout();
        nub->registerService();
        gActive = nub;
        fence();
        armTimer(kBusyMs);
        // Never released: Apple's destructor would give the memory to an allocator it did not come from.
        IOService *host = static_cast<IOService *>(gHostMeta->alloc());
        if (!host || !host->init()) {
            step = -15;
        } else {
            host->setProperty("UsbHostControllerUSB2LPMPolicy", 0ull, 32);      // snps,usb2-lpm-disable, snps,has-lpm-erratum
            host->setProperty("UsbHostControllerUSB3LPMPolicy", 0ull, 32);      // snps,dis-u1-entry-quirk, snps,dis-u2-entry-quirk
            if (!host->attach(nub)) {
                step = -16;
            } else if (!host->start(nub)) {
                host->detach(nub);
                step = -17;
            } else {
                gHost = host;
                gNub = nub;
            }
        }
    }
    OSSafeReleaseNULL(memory);
    OSSafeReleaseNULL(registers);
    OSSafeReleaseNULL(bus);
    if (!step) return 0;
    if (attached) nub->terminate(kIOServiceSynchronous);
    gActive = nullptr;
    __asm__ volatile("dsb sy" ::: "memory");
    (void)armcpu_spi_mask(kIntid, true);
    waitWhile(&gLineBusy);
    (void)thread_call_cancel_wait(gTimer);
    OSSafeReleaseNULL(nub);
    resetMfindexTimeout();
    return step;
}

extern "C" void baldur_usb_host_leave(void)
{
    if (!gNub) return;
    gNub->terminate(kIOServiceSynchronous);         // as if a card with the controller had been pulled out
    gActive = nullptr;
    __asm__ volatile("dsb sy" ::: "memory");
    (void)armcpu_spi_mask(kIntid, true);
    waitWhile(&gLineBusy);
    (void)thread_call_cancel_wait(gTimer);
    gHost = nullptr;
    gNub->release();
    gNub = nullptr;
    resetMfindexTimeout();
}

extern "C" void baldur_usb_host_tend(uint32_t ms)
{
    if (!gPortLock) {
        IOSleep(ms);
        return;
    }
    uint64_t deadline;
    clock_interval_to_deadline(ms, kMillisecondScale, &deadline);
    IOLockLock(gPortLock);
    if (!gNewPortCount && ms) (void)IOLockSleepDeadline(gPortLock, &gNewPortCount, deadline, THREAD_UNINT);
    while (gNewPortCount) {
        IOService *port = gNewPorts[--gNewPortCount];
        IOLockUnlock(gPortLock);
        floorPort(port);
        port->release();
        IOLockLock(gPortLock);
    }
    IOLockUnlock(gPortLock);
}

// Whether a service belongs to a device on the switched USB 2 lines: its speed property (IOUSBHostFamilyDefinitions.h: "USBSpeed", on the
// device and on its interfaces; a driver sits on an interface, so the providers are looked at too, a few levels up) says low, full or high. A
// SuperSpeed device is on the bottom connector's USB 3 pairs instead, whatever the lines do; a USB 2 device behind a USB 3 hub is on the lines,
// since the hub's USB 2 half is. Without the property the service counts, as everything did before this distinction.
bool onUsb2Lines(IOService *service)
{
    IORegistryEntry *entry = service;
    entry->retain();
    bool result = true;
    for (int level = 0; entry && level < 4; ++level) {
        OSObject *value = entry->copyProperty("USBSpeed");
        if (OSNumber *speed = OSDynamicCast(OSNumber, value)) {
            const unsigned s = speed->unsigned32BitValue();                         // kIOUSBHostConnectionSpeedFull 1, Low 2, High 3, Super 4...
            result = s >= 1 && s <= 3;
            OSSafeReleaseNULL(value);
            break;
        }
        OSSafeReleaseNULL(value);
        IORegistryEntry *parent = entry->copyParentEntry(gIOServicePlane);
        entry->release();
        entry = parent;
    }
    OSSafeReleaseNULL(entry);
    return result;
}

extern "C" void baldur_usb_host_counts(BaldurUsbCounts *out)
{
    out->interrupts = gInterrupts;
    out->stray = gStray;
    out->served = gServed;
    out->polls = gPolls;
    unsigned devices = 0, storage = 0, busy = 0;
    forEachService("IOUSBHostDevice", [&](IOService *device) {devices += onUsb2Lines(device);});
    forEachService("IOUSBMassStorageDriver", [&](IOService *driver) {storage += onUsb2Lines(driver);});
    // An interface a driver or a program has (a client in the registry), other than a hub's: a device in use, which a move of the lines or a
    // look elsewhere would interrupt. A device nothing drives (a monitor's billboard, say) does not count.
    forEachService("IOUSBHostInterface", [&](IOService *interface) {
        if (number(interface, "bInterfaceClass") != 9 && interface->getClient() && onUsb2Lines(interface)) ++busy;
    });
    out->devices = devices;
    out->storage = storage;
    out->busy = busy;
    out->hid = forEachService("IOUSBHostHIDDevice", [](IOService *) {});
}

extern "C" void baldur_usb_host_report(char *text, size_t size)
{
    size_t used = 0;
    const auto add = [&](int length) {used = length > 0 && used + length < size ? used + length : size - 1;};
    add(snprintf(text, size, "controller state %u, ports", gHost ? static_cast<unsigned>(gHost->getPowerState()) : 0u));
    forEachService("AppleUSBHostPort", [&](IOService *port) {
        add(snprintf(text + used, size - used, " %u", static_cast<unsigned>(port->getPowerState())));
    });
    add(snprintf(text + used, size - used, ", devices"));
    const unsigned devices = forEachService("IOUSBHostDevice", [&](IOService *device) {
        add(snprintf(text + used, size - used, " %04x:%04x", number(device, "idVendor"), number(device, "idProduct")));
    });
    const auto nothing = [](IOService *) {};
    add(snprintf(text + used, size - used, "%s (%u hubs, %u HID interfaces, %u HID event services, %u storage)", devices ? "" : " none",
                 forEachService("AppleUSBHub", nothing), forEachService("IOUSBHostHIDDevice", nothing),
                 forEachService("IOHIDEventService", nothing), forEachService("IOUSBMassStorageDriver", nothing)));
}

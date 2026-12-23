// SPDX-License-Identifier: BSD-2-Clause-Patent
// The two vibration motors of the TB323FU, for short clicks: the on-screen keyboard's keys and long presses.
//
// Boot argument baldur-haptics:
//   0 or absent  nothing at all
//   1            look only: pins, clocks, the bus, and the chips' identification if they are out of reset. No motor register is written.
//   2            the chips are set up once, then every click is one register write per motor
// baldur-haptics-test=1: with level 2, four clicks at the start, half a second apart: right, left, both, both strong.
//
// User space clicks through the service "BaldurHaptics" (IORegistryEntrySetCFProperties), which only notes the wish and returns:
//   BaldurClick = 1 or 2 (a key, a long press); BaldurHapticStrength = 0..3 (off, light, medium, strong; read it back there as well)
//
// What keeps the motors safe: the chip plays a wave of at most 15 ms once and stops by itself, even if this kernel hangs; voltage and strength
// are compared before every click; 60 ms after its start a motor that still plays is stopped, 100 ms after it at the latest its chip is held in
// reset; heat is budgeted (Aw86937.h); any error puts the chip into reset; so do restart and power off.
// Never logged: when single keys were clicked. Clicks are counted in hundreds.
#include "BaldurHaptics.h"
#include "Aw86937.h"
#include "HapticsBus.h"
#include <IOKit/IOLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>

#define BH_LOG(format, ...) IOLog("BALDUR Haptics: " format "\n", ##__VA_ARGS__)

extern kmod_info_t g_kernel_kmod_info;
// This file's static initialiser registers the class below; the build script takes it out of the kernel's own list.
extern "C" void baldur_haptics_meta_init(void) __asm__("__GLOBAL__sub_I_BaldurHaptics.cpp");
extern "C" void baldur_haptics_start(void);

class BaldurHaptics : public IOService {
    OSDeclareDefaultStructors(BaldurHaptics)

public:
    IOReturn setProperties(OSObject *properties) override;
};
OSDefineMetaClassAndStructors(BaldurHaptics, IOService)

namespace {

using namespace baldur_aw;
using baldur_haptics::HapticsBus;

constexpr uint32_t kMaxStrength = 3, kKinds = 2, kTestClick = 0x100;       // kTestClick + motors: for the test at the start
// Wave and strength of a click by kind and setting. 0x80 is what Android uses for its own; a keyboard under ten fingers wants much less.
struct Click {uint8_t wave, gain;};
constexpr Click kClicks[kKinds][kMaxStrength + 1] = {
    {{1, 0}, {1, 0x28}, {1, 0x38}, {1, 0x50}},
    {{2, 0}, {2, 0x40}, {2, 0x60}, {2, 0x80}},
};
constexpr uint32_t kStaleUs = 20000;            // a click that comes later than this after the touch only confuses
constexpr uint32_t kSettleMs = 22, kLimitMs = 60;
static_assert(kLongestUs < kSettleMs * 1000, "the wave is over when the driver looks");
constexpr unsigned kRepairs = 3;

// Constant from the start: the file's initialiser runs late, in publish(), and must not find anything of these to do.
#define FIXED [[clang::require_constant_initialization]]
FIXED HapticsBus gBus;
FIXED Chip<HapticsBus> gChips[HapticsBus::Motors] = {{gBus, HapticsBus::kAddress[HapticsBus::Right]}, {gBus, HapticsBus::kAddress[HapticsBus::Left]}};
const char *const kName[HapticsBus::Motors] = {"right", "left"};
bool gReady[HapticsBus::Motors];
unsigned gRepaired[HapticsBus::Motors];
FIXED Budget gBudget;

IOLock *gLock;
uint32_t gLevel, gStarted, gStrength = 2, gWish, gOpen, gClosing;
uint64_t gWishAt;
struct {uint32_t played, stale, refused, us, mostUs;} gCount;

uint64_t nowUs()
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000;
}
template <typename T> T get(const T &v) {return __atomic_load_n(&v, __ATOMIC_ACQUIRE);}

// Everything off for good: the end of this driver, restart, power off. Register writes only, so it cannot hang.
void silence()
{
    __atomic_store_n(&gOpen, 0u, __ATOMIC_RELEASE);
    for (unsigned m = 0; m < HapticsBus::Motors; ++m) gBus.quiet(m);
}

bool setUp(unsigned m)
{
    if (get(gClosing)) return false;
    gBus.restart(m);
    const int error = gChips[m].prepare();
    if (error || get(gClosing)) gBus.quiet(m);
    const bool ready = !error && !get(gClosing);
    if (error) BH_LOG("%s motor (%#x): not set up (%d), id %#x, events %#x; held in reset", kName[m], gChips[m].address, error, gChips[m].id, gChips[m].events);
    return ready;
}
void repair(unsigned m, const char *why, int error)
{
    gBus.quiet(m);
    gReady[m] = false;
    if (get(gClosing)) return;
    BH_LOG("%s motor: %s (%d, events %#x); in reset", kName[m], why, error, gChips[m].events);
    if (++gRepaired[m] <= kRepairs) gReady[m] = setUp(m);
    else BH_LOG("%s motor: off until the next start", kName[m]);
}

void play(uint32_t wish, uint64_t asked)
{
    const unsigned which = wish >= kTestClick ? wish & 3 : 3;
    const uint32_t strength = get(gStrength);
    const Click click = wish == (kTestClick | 7) ? Click{2, 0x60} : wish >= kTestClick ? Click{1, 0x50} : kClicks[wish - 1][strength];
    if (!click.gain) return;
    uint64_t now = nowUs();
    if (now - asked > kStaleUs) {
        ++gCount.stale;
        return;
    }
    if (!gBudget.spend(now, heat(click.wave, click.gain))) {
        if (++gCount.refused == 1) BH_LOG("too many clicks for the motors: some are left out");
        return;
    }
    bool going[HapticsBus::Motors] = {};
    int error;
    for (unsigned m = 0; m < HapticsBus::Motors; ++m) {
        if (!gReady[m] || !(which & 1u << m)) continue;
        if ((error = gChips[m].check())) repair(m, "has forgotten its setting", error);
        else if ((error = gChips[m].choose(click.wave, click.gain))) repair(m, "does not take the strength", error);
        else going[m] = true;
    }
    for (unsigned m = 0; m < HapticsBus::Motors; ++m)
        if (going[m] && (error = gChips[m].go())) {
            going[m] = false;
            repair(m, "does not start", error);
        }
    if (!going[0] && !going[1]) return;
    const uint64_t began = nowUs();
    const uint32_t took = uint32_t(began - asked);
    gCount.us += took;
    if (took > gCount.mostUs) gCount.mostUs = took;
    if (++gCount.played % 200 == 0 || gCount.played == 20) {
        const uint32_t n = gCount.played == 20 ? 20 : gCount.played == 200 ? 180 : 200;
        BH_LOG("%u clicks: %u us from the wish to the motors (most %u); left out: %u too late, %u too many", gCount.played, gCount.us / n, gCount.mostUs,
               gCount.stale, gCount.refused);
        gCount.us = gCount.mostUs = 0;
    }

    IOSleep(kSettleMs);
    for (unsigned m = 0; m < HapticsBus::Motors; ++m) {
        if (!going[m]) continue;
        bool rests = false;
        while (!(error = gChips[m].resting(&rests)) && !rests && nowUs() - began < kLimitMs * 1000) IOSleep(2);
        if (error || !rests) {                                          // it should have ended by itself long ago
            error = error ? error : gChips[m].stop();
            repair(m, "went on playing", error);
        } else if ((error = gChips[m].faults())) repair(m, "reports a fault", error);
    }
}

void serve()
{
    for (;;) {
        IOLockLock(gLock);
        while (!gWish && !get(gClosing)) IOLockSleep(gLock, &gWish, THREAD_UNINT);
        const uint32_t wish = gWish;
        const uint64_t asked = gWishAt;
        gWish = 0;
        IOLockUnlock(gLock);
        if (get(gClosing)) return;
        play(wish, asked);
        if (!gReady[0] && !gReady[1]) {
            BH_LOG("no motor left: off");
            return;
        }
    }
}

bool wish(uint32_t what)
{
    if (!get(gOpen)) return false;
    IOLockLock(gLock);
    gWish = what;                                                       // two at the same moment are one click
    gWishAt = nowUs();
    IOLockWakeup(gLock, &gWish, true);
    IOLockUnlock(gLock);
    return true;
}

IOReturn powerMessage(void *, void *, UInt32 message, IOService *, void *, vm_size_t)
{
    if (message == kIOMessageSystemWillPowerOff || message == kIOMessageSystemWillRestart || message == kIOMessageSystemPagingOff) {
        __atomic_store_n(&gClosing, 1u, __ATOMIC_RELEASE);
        silence();
        IOLockLock(gLock);
        IOLockWakeup(gLock, &gWish, true);
        IOLockUnlock(gLock);
    }
    return kIOReturnSuccess;
}

BaldurHaptics *publish()
{
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) return nullptr;
    baldur_haptics_meta_init();
    if (OSMetaClass::postModLoad(handle) != kOSReturnSuccess) return nullptr;
    IOService *platform = IOService::getPlatform();
    BaldurHaptics *service = OSTypeAlloc(BaldurHaptics);
    if (!service || !service->init() || !platform || !service->attach(platform)) return nullptr;
    if (!service->start(platform)) {
        service->detach(platform);
        return nullptr;
    }
    service->setProperty("BaldurHapticStrength", gStrength, 32);
    service->registerService();
    return service;
}

void look()
{
    for (unsigned m = 0; m < HapticsBus::Motors; ++m) {
        if (!gBus.awake(m)) {
            BH_LOG("%s motor (%#x): held in reset, not asked", kName[m], gChips[m].address);
            continue;
        }
        const int error = gChips[m].identify();
        BH_LOG("%s motor (%#x): id %#x revision %#x (%d)%s", kName[m], gChips[m].address, gChips[m].id, gChips[m].revision, error,
               error ? "" : ", an AW86937");
    }
}

void worker()
{
    BH_LOG("level %u, strength %u", gLevel, gStrength);
    int error = gBus.open(gLevel >= 2);
    if (error) {
        BH_LOG("no bus (%d): no clicks", error);
        return;
    }
    if (gLevel < 2) {
        look();
        return;
    }
    IONotifier *notifier = IOService::getPMRootDomain() ? registerPrioritySleepWakeInterest(powerMessage, nullptr) : nullptr;
    for (unsigned m = 0; m < HapticsBus::Motors; ++m)
        if ((gReady[m] = setUp(m)))
            BH_LOG("%s motor (%#x): AW86937 revision %#x ready, %u mV at most", kName[m], gChips[m].address, gChips[m].revision, kBoostMv);
    if (!gReady[0] && !gReady[1]) return;
    if (!notifier) BH_LOG("not told about a restart; the waves end by themselves");
    uint32_t test = 0;
    if (PE_parse_boot_argn("baldur-haptics-test", &test, sizeof test) && test) {
        BH_LOG("test: right, left, both, both strong");
        static constexpr uint32_t kSteps[] = {1, 2, 3, 7};
        for (uint32_t what : kSteps) {
            play(kTestClick | what, nowUs());
            IOSleep(500);
        }
        BH_LOG("test done: %u of 4 played", gCount.played);
    }
    __atomic_store_n(&gOpen, get(gClosing) ? 0u : 1u, __ATOMIC_RELEASE);
    BH_LOG("%s", publish() ? "ready: service BaldurHaptics" : "no service: only the kernel can click");
    serve();
}

void run(void *, wait_result_t)
{
    worker();
    if (gLevel >= 2) silence();
    (void)thread_terminate(current_thread());
}

}  // namespace

extern "C" bool baldur_haptics_click(uint32_t kind) {return kind >= 1 && kind <= kKinds && get(gStrength) && wish(kind);}

IOReturn BaldurHaptics::setProperties(OSObject *properties)
{
    OSDictionary *dictionary = OSDynamicCast(OSDictionary, properties);
    if (!dictionary) return kIOReturnBadArgument;
    if (OSNumber *kind = OSDynamicCast(OSNumber, dictionary->getObject("BaldurClick"))) {
        if (!get(gStrength)) return kIOReturnSuccess;                   // switched off is not an error
        return baldur_haptics_click(kind->unsigned32BitValue()) ? kIOReturnSuccess : kIOReturnNotReady;
    }
    if (OSNumber *strength = OSDynamicCast(OSNumber, dictionary->getObject("BaldurHapticStrength"))) {
        const uint32_t value = strength->unsigned32BitValue();
        if (value > kMaxStrength) return kIOReturnBadArgument;
        __atomic_store_n(&gStrength, value, __ATOMIC_RELEASE);
        setProperty("BaldurHapticStrength", value, 32);
        return kIOReturnSuccess;
    }
    return kIOReturnUnsupported;
}

extern "C" void baldur_haptics_start(void)
{
    if (!PE_parse_boot_argn("baldur-haptics", &gLevel, sizeof gLevel) || !gLevel) return;
    if (__atomic_exchange_n(&gStarted, 1u, __ATOMIC_ACQ_REL)) return;
    gLock = IOLockAlloc();
    thread_t thread = nullptr;
    const kern_return_t result = gLock ? kernel_thread_start(run, nullptr, &thread) : KERN_RESOURCE_SHORTAGE;
    if (result == KERN_SUCCESS) thread_deallocate(thread);
    else BH_LOG("no thread (%d)", result);
}

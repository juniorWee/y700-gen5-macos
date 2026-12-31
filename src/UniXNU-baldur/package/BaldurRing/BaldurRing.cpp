// SPDX-License-Identifier: BSD-2-Clause-Patent
// The light ring around the rear camera of the TB323FU.
//
// Boot argument baldur-ring:
//   0 or absent  nothing at all
//   1            look only: the reset pin and the chip's registers are read and logged. Nothing is written to the chip or the PMIC
//   2            the ring, dark until somebody chooses; service "BaldurRing" (IORegistryEntrySetCFProperties), for root and the user at the screen:
//                  BaldurRingMode 0..5 (off, one colour, battery, temperature, slow colour cycle, rotating colours), BaldurRingColour 0xRRGGBB,
//                  BaldurRingOnlyOnCable yes/no. Any of them, together or alone; one bad value and none of them counts
//   3            the same after a self test of about 50 s: every look for some seconds, one line in the log for each. The first setting that does
//                  not hold ends the test and the driver
//
// The effects run in the chip. This driver sends a command when the look changes and otherwise sleeps: it is woken by a choice, by the panel, and,
// where the look depends on it, by the battery driver's readings. It has no timer.
// What keeps the ring and its neighbours safe: 10 mA at most and only registers and values that RingHw.h names (never the chip's flash); the bus is
// shared under a lock, a few milliseconds at a time; every wait ends; the first transfer that fails is the last but for the attempt to go dark.
// The chip's reset pin is raised for a look and put back as it was found when the ring is dark (RingPin.h). If the chip was awake at the start,
// the pin is never written, and dark means the chip's own switch.
#include "BaldurRing.h"
#include <IOKit/IOLib.h>
#define BR_LOG(format, ...) IOLog("BALDUR Ring: " format "\n", ##__VA_ARGS__)
#define BT_LOG BR_LOG                                                           // TorchSpmi.h's lines
#include "RingPin.h"
#include "RingPolicy.h"
#include "RingWire.h"
#include <IOKit/IOKitKeysPrivate.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>

extern "C" bool baldur_screen_lit(void) __attribute__((weak_import));           // package/BaldurPlatform
extern "C" int baldur_platform_battery_charge(void);
extern "C" int32_t baldur_platform_battery_temp_deci(void);
extern kmod_info_t g_kernel_kmod_info;
// This file's static initialiser registers the class below; the build script takes it out of the kernel's own list.
extern "C" void baldur_ring_meta_init(void) __asm__("__GLOBAL__sub_I_BaldurRing.cpp");

class BaldurRing : public IOService {
    OSDeclareDefaultStructors(BaldurRing)

public:
    IOReturn setProperties(OSObject *properties) override;
};
OSDefineMetaClassAndStructors(BaldurRing, IOService)

namespace {

using namespace baldur_ring;

constexpr uint32_t kLines = 60, kGapMs = 200, kWakeMs = 10;                     // kWakeMs: after the reset pin has risen; Linux waits 2 to 3
// Before sleep and restart, from the moment that power management asks: the bus may be used so long, the PMIC so long, and so long it waits.
constexpr uint32_t kBusMs = 1000, kWorkMs = 1300, kDarkMs = 1500;
constexpr unsigned kDarkTries = 3;

// Constant from the start: the file's initialiser runs late, in publish(), and must not find anything of these to do.
#define FIXED [[clang::require_constant_initialization]]
FIXED RingWire gWire;
FIXED Chip<RingWire> gChip(gWire);
FIXED Policy gPolicy;
FIXED baldur_torch::Bus gPmic({kResetPin, kPinType, kPinSubtype, "the ring's reset pin"});
FIXED ResetPin<baldur_torch::Bus> gPin(gPmic);
bool gHeld;                                     // the chip was in reset at the start and the pin is ours to raise: dark means in reset again

IOLock *gLock;                                  // the choice, the wishes and what is said of them
Choice gChoice;
uint32_t gWish, gServed;                        // counts: a wish is anything after which the look may be another
bool gAsleep, gClosing, gOver;                  // gOver: this driver has ended its work
uint32_t gHurry;                                // gAsleep or gClosing, for a look without the lock
uint64_t gUntil;                                // ms; not 0: the ring has to be dark by then, and nothing of ours is sent after it
uint32_t gOpen, gLevel, gLines, gSent;
Look gShown;
Command gRunning;
BaldurRing *gService;

template <typename T> T get(const T &v) {return __atomic_load_n(&v, __ATOMIC_ACQUIRE);}
bool hurry() {return get(gHurry) != 0;}
uint64_t nowMs()
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000;
}

bool pinLate()
{
    const uint64_t until = get(gUntil);
    return until && nowMs() >= until;
}
bool busLate()                                  // earlier: the pin alone makes the ring dark too, so it gets the rest
{
    const uint64_t until = get(gUntil);
    return until && nowMs() + (kWorkMs - kBusMs) >= until;
}

void wishLocked()
{
    ++gWish;
    IOLockWakeup(gLock, &gWish, false);
}

// With the lock.
World worldLocked()
{
    World w;
    w.lit = !baldur_screen_lit || baldur_screen_lit();
    w.asleep = gAsleep;
    w.closing = gClosing;
    const int charge = baldur_platform_battery_charge();
    if (charge >= 0) {
        w.percent = (charge & 0xff) > 100 ? 100 : charge & 0xff;
        w.charging = charge & 0x100;
        w.cable = charge & 0x200;
    }
    w.deci = baldur_platform_battery_temp_deci();
    return w;
}

// The chip out of its reset. The pin is back as found, or gPin.raised(), if this fails.
int wakeChip()
{
    int error = gPin.raised() ? gPin.restore() : 0;                     // left half way when the time before a sleep was over
    if (!error) error = gPin.raise();
    if (error) return error;
    IOSleep(kWakeMs);
    return gChip.identify();
}

// The chip's own switch, then the pin as it was found. 0: the ring is dark. A chip in reset is dark whatever the bus said, but an error of the bus
// is still handed up, unless it was only that the bus was not free in time.
int dark()
{
    const int error = gChip.on ? gChip.dark() : 0;
    if (!gPin.raised()) return error;
    const int pin = gPin.restore();
    if (gPin.low()) gChip.on = false;
    if (pin) return pin;
    return error == kLate ? 0 : error;
}

// The look on the ring. 0, kStopped (dark, because the tablet sleeps or restarts), kLate (the same, but the time was over before all was done), or
// the error that ends this driver.
int apply(const Look &look, uint32_t *tookMs)
{
    const uint64_t from = nowMs();
    int error = 0;
    Command command;
    if (!commandFor(look, &command)) {
        error = dark();
        gRunning.length = 0;
    } else if (!gChip.on || !command.same(gRunning)) {
        if (gHeld && !gPin.up()) error = wakeChip();
        if (!error) error = gChip.show(command);
        gRunning = command;
        if (!error) ++gSent;
        if (error == kStopped || error == kLate) {
            gRunning.length = 0;
            const int off = dark();
            error = off ? off : int(kStopped);
        }
    }
    *tookMs = uint32_t(nowMs() - from);
    if (!error) gShown = look;
    if (error == kStopped || error == kLate) gShown = {};
    return error;
}

const char *reason(int error)
{
    switch (error) {
    case 0: return "no error";
    case kRefused: return "a register or value that this driver may not write";
    case kStopped: return "the tablet sleeps or restarts";
    case kNotTaken: return "the chip did not take a setting";
    case kStranger: return "not an AW22127";
    case kBusy: return "the bus was never free, or a line is held";
    case kLate: return "the time for it was over";
    case kPinDead: return "the PMIC does not answer, or refused";
    case kPinKept: return "the reset pin did not take a setting";
    case kPinStrange: return "the reset pin is not as it was found";
    case baldur_i2c::kNoAnswer: return "no answer";
    case baldur_i2c::kClockHeld: return "the clock is held down";
    default: return "a transfer failed";
    }
}

// Nothing more is done, and nobody waits for it.
void ended()
{
    IOLockLock(gLock);
    gOver = true;
    IOLockWakeup(gLock, &gServed, false);
    IOLockUnlock(gLock);
}

// The end of this driver's work: dark if the chip or its reset pin still listens, and nothing after that.
void over(const char *what, int error)
{
    int off = 0;
    for (unsigned i = 0; (gChip.on || gPin.raised()) && off != kLate && i < kDarkTries; ++i) {
        if (i) IOSleep(20);
        off = dark();
    }
    BR_LOG("STOPPED %s: %s (%d). The ring is %s%s; nothing more is sent until the next start", what, reason(error), error,
           gChip.on ? "NOT KNOWN TO BE DARK" : "dark", gPin.raised() ? ", its reset pin NOT AS FOUND" : gHeld ? ", its reset pin as found" : "");
    if (gChip.on || gPin.raised()) BR_LOG("going dark failed too: %s (%d), register %02x of the pin said %02x", reason(off), off, gPin.failedAt, gPin.says);
    __atomic_store_n(&gOpen, 0u, __ATOMIC_RELEASE);
    ended();
    if (gService) gService->setProperty("BaldurRingReady", false);
}

void serve()
{
    for (;;) {
        IOLockLock(gLock);
        while (gServed == gWish) IOLockSleep(gLock, &gWish, THREAD_UNINT);
        const uint32_t wish = gWish;                                    // of several wishes only the newest is looked at
        const Choice choice = gChoice;
        const World world = worldLocked();
        IOLockUnlock(gLock);
        const Look look = gPolicy.look(choice, world), before = gShown;
        uint32_t ms = 0;
        const int error = apply(look, &ms);
        if (error && error != kStopped && error != kLate) return over(kModeName[unsigned(choice.mode)], error);
        if (error == kLate)                                             // after a sleep the next round tries again: dark() knows what is left to do
            BR_LOG("%s before %s: the time for it was over after %u ms", gChip.on ? "NOT KNOWN TO BE DARK" : "dark, but the reset pin is NOT AS FOUND",
                   world.closing ? "the restart" : "sleep", kWorkMs);
        const bool changed = !(before == gShown);
        if (changed && ++gLines <= kLines)
            BR_LOG("%s: %s %06x in %u ms (panel %s, battery %d%%%s%s, %d tenths of a degree%s)%s", kModeName[unsigned(choice.mode)],
                   kKindName[unsigned(gShown.kind)], gShown.colour, ms, world.lit ? "lit" : "dark", world.percent, world.charging ? ", charging" : "",
                   world.cable ? ", on the cable" : "", world.deci, world.closing ? ", restart" : world.asleep ? ", sleep" : "",
                   gLines == kLines ? "; no more such lines" : "");
        IOLockLock(gLock);
        gServed = wish;
        IOLockWakeup(gLock, &gServed, false);
        const bool last = world.closing;
        gOver = gOver || last;
        IOLockUnlock(gLock);
        if (last) return;
        if (changed && !hurry()) IOSleep(kGapMs);                       // whoever wishes all the time gets five commands a second at most
    }
}

// On the thread of power management, which waits: the ring is dark when this returns, or the log says why not. All the messages of one restart
// share one deadline.
IOReturn powerMessage(void *, void *, UInt32 message, IOService *, void *, vm_size_t)
{
    const bool leaving = message == kIOMessageSystemWillPowerOff || message == kIOMessageSystemWillRestart || message == kIOMessageSystemPagingOff;
    if (!leaving && message != kIOMessageSystemWillSleep && message != kIOMessageSystemWillNotSleep && message != kIOMessageSystemHasPoweredOn)
        return kIOReturnSuccess;
    IOLockLock(gLock);
    if (leaving) gClosing = true;
    else gAsleep = message == kIOMessageSystemWillSleep;
    const bool hurried = gClosing || gAsleep;
    const uint64_t now = nowMs();
    if (!hurried) __atomic_store_n(&gUntil, uint64_t(0), __ATOMIC_RELEASE);
    else if (!gUntil) __atomic_store_n(&gUntil, now + kWorkMs, __ATOMIC_RELEASE);
    __atomic_store_n(&gHurry, hurried ? 1u : 0u, __ATOMIC_RELEASE);
    wishLocked();
    const uint32_t mine = gWish;
    if (hurried) {
        const uint64_t end = gUntil + (kDarkMs - kWorkMs);
        uint64_t until = 0;
        clock_interval_to_deadline(end > now ? uint32_t(end - now) : 0, 1000000, &until);
        bool late = false;
        while (!gOver && int32_t(gServed - mine) < 0 && !late) late = IOLockSleepDeadline(gLock, &gServed, until, THREAD_UNINT) == THREAD_TIMED_OUT;
        if (late) BR_LOG("NOT DARK in %u ms before %s", kDarkMs, leaving ? "the restart" : "sleep");
    }
    IOLockUnlock(gLock);
    return kIOReturnSuccess;
}

BaldurRing *publish()
{
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) return nullptr;
    baldur_ring_meta_init();
    if (OSMetaClass::postModLoad(handle) != kOSReturnSuccess) return nullptr;
    IOService *platform = IOService::getPlatform();
    BaldurRing *service = OSTypeAlloc(BaldurRing);
    if (!service || !service->init() || !platform || !service->attach(platform)) return nullptr;
    if (!service->start(platform)) {
        service->detach(platform);
        return nullptr;
    }
    service->setProperty("BaldurRingMode", unsigned(gChoice.mode), 32);
    service->setProperty("BaldurRingColour", gChoice.colour, 32);
    service->setProperty("BaldurRingOnlyOnCable", gChoice.onlyOnCable);
    service->setProperty("BaldurRingReady", true);
    service->registerService();
    return service;
}

// ---- at the start ------------------------------------------------------------------------------------------------------------------------------

int tellChip(const char *when)
{
    const int error = gChip.identify();
    if (error && error != kStranger) {
        BR_LOG("%s: nobody at 0x%02x: %s (%d)", when, kAddress, reason(error), error);
        return error;
    }
    BR_LOG("%s: chip 0x%02x at 0x%02x: %s", when, gChip.id, kAddress, error ? "NOT AN AW22127, left alone" : "an AW22127");
    State s = {};
    const int looked = error ? error : gChip.look(&s);
    if (!looked) BR_LOG("%s: enable %02x, processor %02x, task %02x, interrupts %02x, current %02x, pst %02x", when, s.enable, s.processor, s.task, s.interruptOn, s.current, s.pst);
    else if (!error) BR_LOG("%s: its registers cannot be read: %s (%d)", when, reason(looked), looked);
    if (!looked) gChip.on = s.enable & 1;
    return looked;
}

// The chip answers when this returns 0. The pin is raised only if the chip does not answer and the pin is one of ours, of the kind we know, in one
// of the two states of Pin::holdsReset().
int wake()
{
    const bool known = gPin.look();
    const Pin &pin = gPin.found();
    if (known)
        BR_LOG("reset pin (PMIC block %03x) is %s: type %02x.%02x mode %02x supply %02x pull %02x out %02x strength %02x enable %02x status %02x, %s", kResetPin,
               pin.high() ? "high" : "LOW OR OFF", pin.type, pin.subtype, pin.mode, pin.supply, pin.pull, pin.out, pin.strength, pin.enable, pin.status,
               gPin.ours() ? "ours" : "somebody else's");
    else BR_LOG("reset pin (PMIC block %03x) cannot be read (%d); the chip is asked all the same", kResetPin, gPmic.last);
    int error = tellChip("as found");
    if (error != baldur_i2c::kNoAnswer || !known || pin.high()) return error;
    if (!gPin.mayRaise()) {
        BR_LOG("the chip is in reset, and its pin is not one that this driver may raise: left alone. NO RING");
        return error;
    }
    if (gLevel < 2) {
        BR_LOG("the chip is in reset; level 2 would raise its pin (supply %02x, strength %02x, out %02x, mode %02x, pull %02x)", pinWanted(PinSupply),
               pinWanted(PinStrength), pinWanted(PinOut), pinWanted(PinMode), pinWanted(PinPull));
        return error;
    }
    gHeld = true;
    error = gPin.raise();
    if (error) {
        BR_LOG("reset pin NOT RAISED: %s (%d), register %02x said %02x; the pin is %s", reason(error), error, gPin.failedAt, gPin.says,
               gPin.raised() ? "NOT AS FOUND" : "as found");
        return error;
    }
    BR_LOG("reset pin raised: supply %02x, strength %02x, out %02x, mode %02x, pull %02x, each read back", pinWanted(PinSupply), pinWanted(PinStrength),
           pinWanted(PinOut), pinWanted(PinMode), pinWanted(PinPull));
    IOSleep(kWakeMs);
    return tellChip("out of reset");
}

// Sleeps so long, or until the tablet sleeps or restarts.
void rest(uint32_t ms)
{
    uint64_t until = 0;
    clock_interval_to_deadline(ms, 1000000, &until);
    IOLockLock(gLock);
    while (!gClosing && !gAsleep && IOLockSleepDeadline(gLock, &gWish, until, THREAD_UNINT) != THREAD_TIMED_OUT) {}
    IOLockUnlock(gLock);
}

// Goes the whole way from a choice and a made-up state of the tablet to the ring. False: it ended this driver.
bool selfTest()
{
    struct Step {const char *what; Choice choice; int percent; bool charging; int32_t deci; uint32_t ms;};
    static const Step kSteps[] = {
        {"red", {Mode::One, 0xff0000, false}, 50, false, 300, 3000},
        {"green", {Mode::One, 0x00ff00, false}, 50, false, 300, 3000},
        {"blue", {Mode::One, 0x0000ff, false}, 50, false, 300, 3000},
        {"off", {Mode::Off, 0, false}, 50, false, 300, 500},                    // and out of reset once more
        {"10 %, charging", {Mode::Battery, 0, false}, 10, true, 300, 6000},
        {"60 %, charging", {Mode::Battery, 0, false}, 60, true, 300, 6000},
        {"full", {Mode::Battery, 0, false}, 100, false, 300, 3000},
        {"20 degrees", {Mode::Heat, 0, false}, 50, false, 200, 3000},
        {"45 degrees", {Mode::Heat, 0, false}, 50, false, 450, 3000},
        {"colour cycle", {Mode::Cycle, 0, false}, 50, false, 300, 9000},
        {"rotating colours", {Mode::Turn, 0, false}, 50, false, 300, 7000},
        {"off", {Mode::Off, 0, false}, 50, false, 300, 500},
    };
    constexpr unsigned kCount = sizeof kSteps / sizeof kSteps[0];
    Policy policy;
    unsigned good = 0;
    BR_LOG("self test: %u steps, %u mA at most, level %u of 255", kCount, currentFor(kCap).milliamps, kLevel);
    for (unsigned i = 0; i < kCount && !hurry(); ++i) {
        const Step &step = kSteps[i];
        World world;
        world.percent = step.percent, world.charging = world.cable = step.charging, world.deci = step.deci;
        uint32_t ms = 0;
        State early = {}, late = {};
        int error = apply(policy.look(step.choice, world), &ms);
        if (error == kStopped || error == kLate) break;
        const Look now = gShown;
        rest(100);
        if (!error && gHeld && now.kind == Kind::Dark) {                // in reset: there is nobody to ask
            rest(step.ms);
            if (hurry()) break;
            Pin pin;
            const bool as = !gPin.raised() && gPin.read(&pin) && pin.sameSettings(gPin.found());
            const int answer = gChip.identify();
            if (answer == kLate) break;
            BR_LOG("self test %u/%u: %s: dark in %u ms; reset pin mode %02x out %02x status %02x, asked for its number the chip gives: %s: %s", i + 1, kCount, step.what, ms,
                   pin.mode, pin.out, pin.status, answer ? reason(answer) : "ITS NUMBER", !as ? "NOT AS FOUND" : answer == baldur_i2c::kNoAnswer ? "good" : "NOT IN RESET");
            if (as && answer == baldur_i2c::kNoAnswer) {
                ++good;
                continue;
            }
            over("in the self test", as ? int(kNotTaken) : int(kPinStrange));
            return false;
        }
        if (!error) error = gChip.look(&early);
        rest(step.ms);
        if (!error && !hurry()) error = gChip.look(&late);
        if (hurry() && (!error || error == kLate)) break;
        if (error) {
            BR_LOG("self test %u/%u: %s: FAILED: %s (%d)", i + 1, kCount, step.what, reason(error), error);
            over("in the self test", error);
            return false;
        }
        const bool ok = now.kind == Kind::Dark ? !(early.enable & 1) && !(late.enable & 1)
                                               : (early.enable & late.enable & 1) && early.current == currentFor(kCap).code && late.current == early.current;
        BR_LOG("self test %u/%u: %s: %s %06x, %u bytes in %u ms; enable %02x %02x, processor %02x %02x, task %02x %02x, current %02x %02x, pst %02x %02x: %s", i + 1, kCount,
               step.what, kKindName[unsigned(now.kind)], now.colour, gRunning.length, ms, early.enable, late.enable, early.processor, late.processor, early.task, late.task,
               early.current, late.current, early.pst, late.pst, ok ? "good" : "NOT AS SET");
        if (!ok) {
            over("in the self test", kNotTaken);
            return false;
        }
        ++good;
    }
    if (hurry()) BR_LOG("self test broken off after %u of %u steps: sleep or restart", good, kCount);
    else
        BR_LOG("self test done: %u of %u good, %u commands sent, the bus held for %u us at most, the ring is %s", good, kCount, gSent, gWire.longestUs,
               gChip.on ? "STILL ON" : "dark");
    return true;
}

void work()
{
    BR_LOG("level %u", gLevel);
    if (gLevel > 3) {
        BR_LOG("no such level: nothing is done");
        return;
    }
    if (!gWire.open()) {
        BR_LOG("no pins");
        return;
    }
    if (gLevel < 2) {
        (void)wake();
        return;
    }
    gWire.asked = gPin.asked = hurry;
    gWire.late = busLate;
    gPin.late = pinLate;
    // Before the first write: from here on nobody restarts the tablet without the ring having been put out.
    if (!IOService::getPMRootDomain() || !registerPrioritySleepWakeInterest(powerMessage, nullptr)) {
        BR_LOG("nobody would tell of a restart: the ring is left alone");
        return ended();
    }
    const int error = wake();
    if (error && !gPin.raised()) return ended();
    if (error) return over("at the start", error);
    if (gChip.on) BR_LOG("the chip was on from before this start");
    const int off = dark();
    if (off) return over("at the start", off);
    BR_LOG("dark, %s", gHeld ? "the reset pin as found again; it is raised for each look" : "the reset pin untouched: the chip was awake before this start, and stays so");
    if (gLevel == 3 && !selfTest()) return;
    gService = publish();
    if (!gService) {
        BR_LOG("no service: dark");
        return over("at the start", 0);
    }
    __atomic_store_n(&gOpen, 1u, __ATOMIC_RELEASE);
    BR_LOG("ready: service BaldurRing, off until somebody chooses; %u mA at most", currentFor(kCap).milliamps);
    serve();
}

void run(void *, wait_result_t)
{
    work();
    (void)thread_terminate(current_thread());
}

}  // namespace

extern "C" void baldur_ring_panel(void)
{
    if (!get(gOpen)) return;
    IOLockLock(gLock);
    if (gChoice.mode != Mode::Off) wishLocked();
    IOLockUnlock(gLock);
}
extern "C" void baldur_ring_battery(void)
{
    if (!get(gOpen)) return;
    IOLockLock(gLock);
    if (gChoice.mode == Mode::Battery || gChoice.mode == Mode::Heat || (gChoice.mode != Mode::Off && gChoice.onlyOnCable)) wishLocked();
    IOLockUnlock(gLock);
}

// Everything is looked at before anything counts. A number is taken in its full width: 2^32 + 1 is not 1.
IOReturn BaldurRing::setProperties(OSObject *properties)
{
    if (IOUserClient::clientHasPrivilege(current_task(), kIOClientPrivilegeAdministrator) != kIOReturnSuccess &&
        IOUserClient::clientHasPrivilege(current_task(), kIOClientPrivilegeConsoleUser) != kIOReturnSuccess)
        return kIOReturnNotPrivileged;
    OSDictionary *dictionary = OSDynamicCast(OSDictionary, properties);
    if (!dictionary) return kIOReturnBadArgument;
    OSObject *const mode = dictionary->getObject("BaldurRingMode"), *const colour = dictionary->getObject("BaldurRingColour"),
                   *const cable = dictionary->getObject("BaldurRingOnlyOnCable");
    if (!mode && !colour && !cable) return kIOReturnUnsupported;
    OSNumber *const modeNumber = OSDynamicCast(OSNumber, mode), *const colourNumber = OSDynamicCast(OSNumber, colour);
    OSBoolean *const cableFlag = OSDynamicCast(OSBoolean, cable);
    if ((mode && !(modeNumber && modeNumber->unsigned64BitValue() < kModes)) || (colour && !(colourNumber && colourNumber->unsigned64BitValue() <= 0xffffff)) ||
        (cable && !cableFlag))
        return kIOReturnBadArgument;
    if (!get(gOpen)) return kIOReturnNotReady;
    IOLockLock(gLock);
    if (modeNumber) gChoice.mode = Mode(modeNumber->unsigned8BitValue());
    if (colourNumber) gChoice.colour = colourNumber->unsigned32BitValue();
    if (cableFlag) gChoice.onlyOnCable = cableFlag->isTrue();
    const Choice now = gChoice;
    wishLocked();
    IOLockUnlock(gLock);
    setProperty("BaldurRingMode", unsigned(now.mode), 32);
    setProperty("BaldurRingColour", now.colour, 32);
    setProperty("BaldurRingOnlyOnCable", now.onlyOnCable);
    return kIOReturnSuccess;
}

extern "C" void baldur_ring_start(void)
{
    static uint32_t started;
    if (!PE_parse_boot_argn("baldur-ring", &gLevel, sizeof gLevel) || !gLevel) return;
    if (__atomic_exchange_n(&started, 1u, __ATOMIC_ACQ_REL)) return;
    gLock = IOLockAlloc();
    thread_t thread = nullptr;
    if (gLock && kernel_thread_start(run, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else BR_LOG("no thread");
}

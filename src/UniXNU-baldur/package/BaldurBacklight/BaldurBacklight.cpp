// SPDX-License-Identifier: BSD-2-Clause-Patent
// Screen brightness for the TB323FU: one Awinic AW99706 at I2C address 0x76, alone with the panel's bias chip (0x3e, never addressed
// here) on GPIO 208 (data) and 209 (clock).
//
// Boot argument baldur-backlight:
//   0 or absent  nothing at all: no register access, no class registered; the screen keeps the brightness that UEFI set
//   1            look only: read the chip's registers and log them; nothing is written to the chip
//   2            the same, then a service that macOS takes for Apple's own backlight, so that the brightness slider works
//
// The pins are driven by software (BitI2c.h) for the length of one operation and then get their old configuration back. The serial
// engine behind them (QUP SE12) is not touched, so no clock or power domain has to be on. Only the brightness code, always between
// kMinCode and kMaxCode (PanelCurve.h), and the on/off bit are ever written, and only while the chip answers with its id. After an error
// the chip stays as it is.
//
// The service follows the sheng board's AppleARMBacklight.cpp and UniXNU-iceland's IcelandBacklight.cpp; see UPSTREAM.
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <kern/thread.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSSymbol.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>

#include "Aw99706.h"
#include "BitI2c.h"
#include "PanelCurve.h"

extern kmod_info_t g_kernel_kmod_info;
// This file's static initialiser registers the class below. The build script takes it out of the kernel's own list; startService() runs
// it once Apple's class can be found.
extern "C" void baldur_backlight_meta_init(void) __asm__("__GLOBAL__sub_I_BaldurBacklight.cpp");
extern "C" void baldur_backlight_start(void);
extern "C" bool baldur_backlight_power(bool on);         // BaldurScreen.cpp: macOS's display sleep
extern "C" void baldur_screen_idle(bool dark);
extern "C" uint32_t baldur_panel_turn(void);            // package/BaldurGopDisplay/PanelTurn.cpp
extern "C" void baldur_panel_turn_request(uint32_t turn, bool fromSensor);
extern "C" void baldur_panel_turn_by_sensor(bool on);
extern "C" void baldur_panel_hold_publish(IOService *service);     // PanelHold.cpp: portrait and landscape
extern "C" bool baldur_panel_hold_told(OSDictionary *wishes);
extern "C" bool baldur_panel_white(bool d65);            // PanelScan.cpp
extern "C" bool baldur_audio_effect(uint32_t which);     // BaldurAudio.cpp
extern "C" int32_t baldur_platform_battery_temp_deci(void) __attribute__((weak_import));   // far below zero: not known
extern "C" void baldur_backlight_lit(bool on);          // from package/BaldurPlatform/BaldurScreen.cpp
extern "C" bool baldur_platform_press(uint32_t ms) __attribute__((weak_import));     // BaldurButtons.cpp, for tests

namespace {

namespace chip = baldur_aw99706;
namespace panel = baldur_panel;
static_assert(panel::kMinCode >= chip::kFloor && panel::kMaxCode <= chip::kCeiling, "brightness limits");

// ---------------------------------------------------------------- the two pins

// live.dts pinctrl@f000000: one 4 KiB page per pin from 0x0f100000 (the pages below belong to the secure world). The pinctrl states of
// i2c@890000 name gpio208 (qup2_se4_l0) and gpio209 (qup2_se4_l1). No other driver of ours uses these pages.
constexpr uint64_t kPins = 0x0f100000ull, kPinStride = 0x1000;
constexpr unsigned kDataPin = 208, kClockPin = 209;
constexpr uint32_t kPullUp = 3u << 0, kPullAndFunction = 0x3fu, kOutputEnable = 1u << 9, kForeign = 1u << 11, kForeignToUs = 1u << 12;

struct Pin {
    volatile uint32_t *regs;                                            // [0] configuration; [1] bit 0 the level on the wire, bit 1 our output
    uint32_t config, output, released;

    bool open(unsigned number)
    {
        IODeviceMemory *memory = IODeviceMemory::withRange(kPins + number * kPinStride, kPinStride);
        IOMemoryMap *map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;     // kept for good
        if (memory) memory->release();
        regs = map ? reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress()) : nullptr;
        if (!regs) return false;
        config = regs[0];
        output = regs[1];
        released = (config & ~(kPullAndFunction | kOutputEnable)) | kPullUp;    // plain input with pull-up; drive strength etc. stay
        return true;
    }
    bool ours() const {return !(config & kForeign) || (config & kForeignToUs);}
    void set(unsigned index, uint32_t value)
    {
        regs[index] = value;
        __asm__ volatile("dsb sy" ::: "memory");
    }
    void take()
    {
        set(0, released);
        set(1, 0);                                                      // from now on, enabling the output pulls the line down
    }
    void giveBack()
    {
        set(0, released);
        set(1, output & 2u);
        set(0, config);
    }
    void drive(bool high) {set(0, high ? released : released | kOutputEnable);}
    bool high() const {return regs[1] & 1u;}
};
struct Lines {
    Pin data, clock;
    void sda(bool released) {data.drive(released);}
    void scl(bool released) {clock.drive(released);}
    bool sda() {return data.high();}
    bool scl() {return clock.high();}
    void wait(unsigned us) {IODelay(us);}
};
Lines gLines;

// Half a clock period in microseconds. A failed try doubles it for good, in case the pull-ups are weak: 100, 50, 25, then 12 kHz.
unsigned gHalfPeriod = 5;
void slowDown() {if (gHalfPeriod < 40) gHalfPeriod *= 2;}

// Holds the pins for one operation. Only the driver's own thread uses it.
struct Bus {
    baldur_i2c::Master<Lines> master{gLines, gHalfPeriod};
    Bus()
    {
        gLines.clock.take();
        gLines.data.take();
        IODelay(20);
    }
    ~Bus()
    {
        gLines.data.giveBack();
        gLines.clock.giveBack();
    }
    int read(uint8_t reg, uint8_t *value) {return master.read(chip::kAddress, reg, value);}
    int write(uint8_t reg, uint8_t value) {return master.write(chip::kAddress, reg, value);}
};

// ---------------------------------------------------------------- the service

uint32_t gLevel, gStarted;
void *volatile gService;
const OSMetaClass *gAppleClass;
bool gPosing;

constexpr unsigned kTries = 4, kGiveUpAfter = 5;
constexpr uint32_t kPauseMs = 16, kDarkPollMs = 2000, kFadeMs = 11;       // a step of a fade, beside the milliseconds the chip takes

}  // namespace

// WindowServer and corebrightnessd accept only an object of class AppleARMBacklight, and the name is taken by AppleARMPlatform. So this
// class says it is that one once Apple's class was found. Nothing in this kernel calls Apple's methods on it (AppleM68Buttons and
// AppleSPU, which would, are not part of it), and the object is never freed.
class BaldurBacklight : public IOService {
    OSDeclareDefaultStructors(BaldurBacklight)

public:
    bool start(IOService *provider) override;
    IOReturn setProperties(OSObject *properties) override;
    void serve();
    void setLit(bool on);
    uint32_t firstCode;

private:
    IOLock *lock;
    uint32_t wanted;
    bool pending, wantDark;
    uint32_t requests;

    void publishLevel(uint32_t code);
    void publishRange();
    bool fade(uint32_t to, bool toDark, uint32_t *shown);
};

#if __has_feature(ptrauth_calls)
// OSDefineMetaClassAndStructors(BaldurBacklight, IOService), with a getMetaClass that can answer Apple's class.
BaldurBacklight::MetaClass BaldurBacklight::gMetaClass;
const OSMetaClass *const BaldurBacklight::metaClass = &BaldurBacklight::gMetaClass;
const OSMetaClass *const BaldurBacklight::superClass = &IOService::gMetaClass;
BaldurBacklight::BaldurBacklight(const OSMetaClass *meta) : IOService(meta) {}
BaldurBacklight::~BaldurBacklight() {}
const OSMetaClass *BaldurBacklight::getMetaClass() const
{
    return __atomic_load_n(&gPosing, __ATOMIC_ACQUIRE) ? gAppleClass : &gMetaClass;
}
OSMetaClassConstructorInit(BaldurBacklight, IOService, )
OSDefineDefaultStructors(BaldurBacklight, IOService)
#else
#error "the kernel of this board is arm64e; without pointer authentication the class has to pose in another way"
#endif

namespace {

void setNumber(OSDictionary *dictionary, const char *key, uint32_t value)
{
    if (OSNumber *number = OSNumber::withNumber(static_cast<unsigned long long>(value), 32)) {
        dictionary->setObject(key, number);
        number->release();
    }
}
void setRange(OSDictionary *dictionary, const char *key, uint32_t min, uint32_t max, uint32_t value)
{
    if (OSDictionary *range = OSDictionary::withCapacity(3)) {
        setNumber(range, "min", min);
        setNumber(range, "max", max);
        setNumber(range, "value", value);
        dictionary->setObject(key, range);
        range->release();
    }
}
void setData(IOService *service, const char *key, const void *bytes, unsigned size)
{
    if (OSData *data = OSData::withBytes(bytes, size)) {
        service->setProperty(key, data);
        data->release();
    }
}

}  // namespace

// What macOS reads back as the present brightness.
void BaldurBacklight::publishLevel(uint32_t code)
{
    using namespace panel;
    OSDictionary *parameters = OSDictionary::withCapacity(2);
    if (!parameters) return;
    setRange(parameters, "brightness", kMinCode, kMaxCode, code);
    setRange(parameters, "BrightnessMilliNits", milliNits(nitsForCode(kMinCode)), milliNits(nitsForCode(kMaxCode)), milliNits(nitsForCode(code)));
    setProperty("IODisplayParameters", parameters);
    parameters->release();
}

// The units are the ones that BrightnessControl of 26C5035r reads: everything here in 16.16 nits.
void BaldurBacklight::publishRange()
{
    static constexpr panel::Table table = panel::sliderTable();
    const uint32_t low = static_cast<uint32_t>(table.nits[0]), middle = static_cast<uint32_t>(table.nits[panel::kSteps / 2]),
                   high = static_cast<uint32_t>(table.nits[panel::kSteps - 1]);
    const uint8_t yes = 1;
    setProperty("NativeSandboxGrantProcess", "backboardd,WindowServer,corebrightnessd");
    setProperty("backlight-control", true);
    setData(this, "force-brightness-control", &yes, sizeof yes);
    setData(this, "backlight-marketing-table", table.nits, sizeof table.nits);
    setData(this, "LmaxProduct", &high, sizeof high);
    setProperty("LminProduct", static_cast<unsigned long long>(low), 32);
    setProperty("LmidProduct", static_cast<unsigned long long>(middle), 32);
    if (OSDictionary *calibration = OSDictionary::withCapacity(6)) {
        setNumber(calibration, "lMinProduct", low);
        setNumber(calibration, "lMidProduct", middle);
        setNumber(calibration, "lMaxProduct", high);
        setNumber(calibration, "lMinPanel", low);
        setNumber(calibration, "lMidPanel", middle);
        setNumber(calibration, "lMaxPanel", high);
        setProperty("backlight-calibration-parameters", calibration);
        calibration->release();
    }
}

bool BaldurBacklight::start(IOService *provider)
{
    lock = IOLockAlloc();
    if (!lock || !IOService::start(provider)) return false;
    wanted = firstCode;
    publishRange();
    publishLevel(panel::clampCode(firstCode));
    baldur_panel_hold_publish(this);
    registerService();
    return true;
}

// Called by WindowServer for every step of a slider movement: only notes the newest wish, never waits for the chip.
IOReturn BaldurBacklight::setProperties(OSObject *properties)
{
    OSDictionary *dictionary = OSDynamicCast(OSDictionary, properties);
    if (!dictionary) return kIOReturnBadArgument;
    // From Y700.app (package/BaldurDesktop/menu), which has no driver of its own to talk to.
    if (OSBoolean *dark = OSDynamicCast(OSBoolean, dictionary->getObject("BaldurIdleDark"))) {
        baldur_screen_idle(dark->isTrue());
        return kIOReturnSuccess;
    }
    if (baldur_panel_hold_told(dictionary)) return kIOReturnSuccess;
    if (OSBoolean *sensor = OSDynamicCast(OSBoolean, dictionary->getObject("BaldurTurnBySensor"))) {
        baldur_panel_turn_by_sensor(sensor->isTrue());
        return kIOReturnSuccess;
    }
    if (OSNumber *sound = OSDynamicCast(OSNumber, dictionary->getObject("BaldurSound"))) return baldur_audio_effect(sound->unsigned32BitValue()) ? kIOReturnSuccess : kIOReturnUnsupported;
    if (OSBoolean *white = OSDynamicCast(OSBoolean, dictionary->getObject("BaldurWhiteD65"))) return baldur_panel_white(white->isTrue()) ? kIOReturnSuccess : kIOReturnUnsupported;
    if (OSNumber *press = OSDynamicCast(OSNumber, dictionary->getObject("BaldurPowerKey")))
        return baldur_platform_press && baldur_platform_press(press->unsigned32BitValue()) ? kIOReturnSuccess : kIOReturnUnsupported;
    if (OSNumber *turn = OSDynamicCast(OSNumber, dictionary->getObject("BaldurTurn"))) {
        baldur_panel_turn_request(turn->unsigned32BitValue(), false);
        setProperty("BaldurTurn", baldur_panel_turn(), 32);
        return kIOReturnSuccess;
    }
    uint32_t code;
    int32_t asked;
    const char *unit;
    if (OSNumber *nits = OSDynamicCast(OSNumber, dictionary->getObject("brightness-nits"))) {
        asked = static_cast<int32_t>(nits->unsigned32BitValue());
        code = panel::codeForNits(asked);
        unit = "/65536 nits";
    } else if (OSNumber *brightness = OSDynamicCast(OSNumber, dictionary->getObject("brightness"))) {
        asked = static_cast<int32_t>(brightness->unsigned32BitValue());
        code = asked < 0 ? panel::kMinCode : panel::clampCode(static_cast<uint32_t>(asked));
        unit = "";
    } else {
        return kIOReturnSuccess;                                        // fade times and the like: nothing to do
    }
    (void)baldur_backlight_power(asked > 0);                            // 0 is how macOS switches the display off
    if (asked <= 0) return kIOReturnSuccess;
    IOLockLock(lock);
    wanted = code;
    pending = true;
    const uint32_t count = ++requests;
    IOLockWakeup(lock, &pending, true);
    IOLockUnlock(lock);
    publishLevel(code);
    if (count <= 12 || count % 512 == 0) IOLog("BALDUR Backlight: request %u: %d%s -> code %u\n", count, asked, unit, code);
    return kIOReturnSuccess;
}

void BaldurBacklight::setLit(bool on)
{
    IOLockLock(lock);
    wantDark = !on;
    pending = true;
    IOLockWakeup(lock, &pending, true);
    IOLockUnlock(lock);
}

// Step by step to the code `to`. false: the wish changed on the way (dark after all, or lit after all), or the chip did not take a step.
bool BaldurBacklight::fade(uint32_t to, bool toDark, uint32_t *shown)
{
    while (*shown != to) {
        {
            Bus bus;
            if (chip::setCode(bus, panel::fadeStep(*shown, to), shown)) return false;
        }
        IOSleep(kFadeMs);
        IOLockLock(lock);
        const bool changed = wantDark != toDark;
        IOLockUnlock(lock);
        if (changed) return false;
    }
    return true;
}

// The driver's own thread.
void BaldurBacklight::serve()
{
    uint32_t fades = 1;                                                 // baldur-fade=0: dark and lit at once
    (void)PE_parse_boot_argn("baldur-fade", &fades, sizeof fades);
    bool off = false, rising = false;                                   // rising: the brightness comes back by degrees
    uint32_t failures = 0, written = 0, shown = firstCode;
    bool dark = false, warm = true;
    while (failures < kGiveUpAfter) {
        bool looking = false;                                           // nothing asked for: has the tablet become warm or cool?
        IOLockLock(lock);
        while (!pending) {
            if (!dark && (wanted <= panel::kWarmCode || wantDark)) {
                IOLockSleep(lock, &pending, THREAD_UNINT);
                continue;
            }
            AbsoluteTime deadline;
            clock_interval_to_deadline(dark ? kDarkPollMs : 5000, kMillisecondScale, &deadline);
            if (IOLockSleepDeadline(lock, &pending, deadline, THREAD_UNINT) == THREAD_TIMED_OUT) break;     // look whether it is on again
        }
        uint32_t code = wanted;
        const bool wantOff = wantDark;
        looking = !pending && !dark;
        pending = false;
        IOLockUnlock(lock);
        if (code > panel::kWarmCode) {
            const bool before = warm;
            warm = panel::isWarm(warm, baldur_platform_battery_temp_deci ? baldur_platform_battery_temp_deci() : 10000);
            if (warm) code = panel::kWarmCode;
            if (looking && warm == before) continue;
        }

        if (fades && wantOff && !off) {
            rising = true;
            (void)fade(panel::kMinCode, true, &shown);
            IOLockLock(lock);
            const bool stays = wantDark;
            IOLockUnlock(lock);
            if (!stays) continue;                                       // the wish for light is still pending
        }
        if (wantOff != off) {
            int switched = 0;
            for (unsigned i = 0; i < kTries; ++i) {
                if (i) IOSleep(5);
                Bus bus;
                switched = chip::setLit(bus, !wantOff);
                if (!switched) break;
                slowDown();
            }
            if (!switched) off = wantOff;
            else IOLog("BALDUR Backlight: switching %s failed (%d)\n", wantOff ? "off" : "on", switched);
            if (switched && !wantOff) {                                 // never leave the user in the dark: until it works
                IOSleep(200);
                IOLockLock(lock);
                pending = true;
                IOLockUnlock(lock);
                continue;
            }
        }
        if (off) continue;                                              // the newest brightness is written when it is on again

        if (rising) {
            rising = false;
            if (!fade(code, false, &shown)) {
                IOLockLock(lock);
                const bool again = wantDark;
                IOLockUnlock(lock);
                if (again) continue;                                    // dark again before it was bright
            }
        }
        int result = 0;
        for (unsigned i = 0; i < kTries; ++i) {
            if (i) IOSleep(5);
            Bus bus;
            result = chip::setCode(bus, code, &shown);
            if (result >= 0) break;
            slowDown();
        }
        if (result == chip::kSwitchedOff) {
            if (!dark) IOLog("BALDUR Backlight: the chip was switched off by somebody else; code %u waits until it is on again\n", code);
            dark = true;
            continue;
        }
        if (result) {
            ++failures;
            IOLog("BALDUR Backlight: code %u failed (%d) %u times, the chip holds %u%s\n", code, result, kTries, shown,
                  failures == kGiveUpAfter ? "; giving up, the brightness stays as it is until the next boot" : "");
        } else {
            if (dark) IOLog("BALDUR Backlight: the chip is on again, code %u written\n", code);
            dark = false;
            failures = 0;
            if (++written <= 4) IOLog("BALDUR Backlight: code %u is in the chip\n", shown);
        }
        IOSleep(kPauseMs);
    }
}

namespace {

// Level 2. Runs once, on the driver's thread; returns only when there is nothing left to serve.
void startService(uint32_t code)
{
    const OSSymbol *name = OSSymbol::withCString("AppleARMBacklight");
    if (!name) return;
    gAppleClass = OSMetaClass::getMetaClassWithName(name);
    if (!gAppleClass) {
        IOLog("BALDUR Backlight: loading com.apple.driver.AppleARMPlatform for its class\n");
        const OSReturn loaded = OSKextLoadKextWithIdentifier("com.apple.driver.AppleARMPlatform");
        gAppleClass = OSMetaClass::getMetaClassWithName(name);
        IOLog("BALDUR Backlight: load result %x, class %s\n", loaded, gAppleClass ? "found" : "missing");
    }
    name->release();
    if (!gAppleClass) {                                                 // "backlight-control" without the class stops the display server
        IOLog("BALDUR Backlight: no AppleARMBacklight class, no brightness control\n");
        return;
    }
    IOLog("BALDUR Backlight: registering the service class\n");
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) {
        IOLog("BALDUR Backlight: preModLoad failed\n");
        return;
    }
    baldur_backlight_meta_init();
    const OSReturn status = OSMetaClass::postModLoad(handle);
    if (status != kOSReturnSuccess) {
        IOLog("BALDUR Backlight: postModLoad failed (%x)\n", status);
        return;
    }
    IOService *platform = IOService::getPlatform();
    BaldurBacklight *service = OSTypeAlloc(BaldurBacklight);
    if (!service || !service->init()) {
        IOLog("BALDUR Backlight: no service object\n");
        return;
    }
    service->firstCode = code;
    gAppleClass->instanceConstructed();                                 // counts as one of its objects, so its kext is never unloaded as idle
    __atomic_store_n(&gPosing, true, __ATOMIC_RELEASE);
    IOLog("BALDUR Backlight: publishing the brightness service\n");
    if (!platform || !service->attach(platform)) {
        IOLog("BALDUR Backlight: could not attach to the platform\n");
        return;
    }
    if (!service->start(platform)) {
        IOLog("BALDUR Backlight: the service did not start\n");
        service->detach(platform);
        return;
    }
    IOLog("BALDUR Backlight: ready, codes %u..%u, %u..%u millinits, now %u\n", panel::kMinCode, panel::kMaxCode,
          panel::milliNits(panel::nitsForCode(panel::kMinCode)), panel::milliNits(panel::nitsForCode(panel::kMaxCode)), code);
    __atomic_store_n(&gService, static_cast<void *>(service), __ATOMIC_RELEASE);
    service->serve();
}

void worker(void *, wait_result_t)
{
    IOLog("BALDUR Backlight: level %u, mapping GPIO %u and %u at 0x%llx\n", gLevel, kDataPin, kClockPin, kPins + kDataPin * kPinStride);
    if (!gLines.data.open(kDataPin) || !gLines.clock.open(kClockPin)) {
        IOLog("BALDUR Backlight: the pins could not be mapped, nothing changed\n");
        return;
    }
    const Pin &data = gLines.data, &clock = gLines.clock;
    IOLog("BALDUR Backlight: data %08x/%x, clock %08x/%x (configuration/level)\n", data.config, data.output, clock.config, clock.output);
    if (!data.ours() || !clock.ours()) {
        IOLog("BALDUR Backlight: a pin belongs to another processor, nothing changed\n");
        return;
    }

    IOLog("BALDUR Backlight: reading the AW99706 at 0x%02x\n", chip::kAddress);
    chip::Look look = {};
    int result = 0;
    for (unsigned i = 0; i < kTries; ++i) {
        if (i) IOSleep(10);
        look = {};
        Bus bus;
        result = chip::look(bus, &look);
        if (!result) break;
        IOLog("BALDUR Backlight: try %u: result %d, id %02x (half period %u us)\n", i + 1, result, look.id, gHalfPeriod);
        slowDown();
    }
    if (result) {
        IOLog("BALDUR Backlight: no AW99706 found, the backlight stays as UEFI set it\n");
        return;
    }
    const uint8_t *r = look.reg;
    IOLog("BALDUR Backlight: id %02x; 00: %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n", look.id, r[0], r[1], r[2], r[3], r[4], r[5],
          r[6], r[7], r[8], r[9], r[10], r[11], r[12], r[13]);
    IOLog("BALDUR Backlight: code %u (%u millinits), %s%s; flags/open/short left over %02x %02x %02x, now %02x %02x %02x%s\n", look.code(),
          panel::milliNits(panel::nitsForCode(look.code())), look.lit() ? "on" : "OFF", look.familiar() ? "" : ", unfamiliar configuration", look.first[0],
          look.first[1], look.first[2], look.now[0], look.now[1], look.now[2], look.faulty() ? ": a fault that stays" : "");
    if (gLevel < 2) {
        IOLog("BALDUR Backlight: level 1, nothing written\n");
        return;
    }
    if (!look.lit()) {
        IOLog("BALDUR Backlight: the chip is switched off, it is left alone\n");
        return;
    }
    startService(look.code());
}

void run(void *argument, wait_result_t result)
{
    worker(argument, result);
    thread_terminate(current_thread());
}

}  // namespace

extern "C" void baldur_backlight_lit(bool on)
{
    if (auto *service = static_cast<BaldurBacklight *>(__atomic_load_n(&gService, __ATOMIC_ACQUIRE))) service->setLit(on);
}

extern "C" void baldur_backlight_start(void)
{
    if (!PE_parse_boot_argn("baldur-backlight", &gLevel, sizeof gLevel) || !gLevel) return;
    if (__atomic_exchange_n(&gStarted, 1u, __ATOMIC_ACQ_REL)) return;
    thread_t thread = nullptr;
    const kern_return_t result = kernel_thread_start(run, nullptr, &thread);
    if (result == KERN_SUCCESS) thread_deallocate(thread);
    else IOLog("BALDUR Backlight: no thread (%d)\n", result);
}

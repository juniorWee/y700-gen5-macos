// SPDX-License-Identifier: BSD-2-Clause-Patent
// The light in the room, for the brightness of the screen. The value comes from the sensor hub (BaldurSensors.cpp, baldur-sensors=2).
//   baldur-light=0   nothing (default): the hub is not even asked for the sensor
//   baldur-light=1   look only: the log tells the light, nobody else hears of it
//   baldur-light=2   macOS gets a built-in light sensor, once the first value is there: its settings show "Automatically adjust brightness"
//                    baldur-light-calm=<percent>: how far the light has to move, and to stay there for a while, before macOS hears of it (40;
//                    0: every value, as it comes). Every change is a fade in which each refresh costs a whole picture: class Calm
//   baldur-light=3   instead of that a loop of our own sets the brightness; "BaldurAutoBrightness" 0/1 on the service BaldurLight switches it
// For level 2 an object of Apple's own class IOHIDEventService is made at run time, as BaldurTouch does for IOHIDDevice: the class is not in
// any kext we can link, its table is taken from the running one and two entries are replaced. What CoreBrightness wants to see on it is from
// UniXNU-babylon (same build of macOS) and from its disassembly; the values without colour, because this sensor has none (docs/baldur-light.md).
#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <kern/clock.h>
#include <libkern/OSKextLib.h>
#include <libkern/c++/OSArray.h>
#include <libkern/c++/OSBoolean.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
#include <libkern/c++/OSString.h>
#include <libkern/c++/OSSymbol.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>
#include <ptrauth.h>

#include "BaldurLight.h"
#include "BaldurLightLogic.h"
#include "BaldurLightSlots.h"                                       // scripts/baldur_light_abi.py: Apple's class in the pinned kernel collection

#define BL_LOG(format, ...) IOLog("BALDUR Light: " format "\n", ##__VA_ARGS__)

extern kmod_info_t g_kernel_kmod_info;
// This file's static initialiser registers the class below; the build script takes it out of the kernel's own list.
extern "C" void baldur_light_meta_init(void) __asm__("__GLOBAL__sub_I_BaldurLight.cpp");

class BaldurLight : public IOService {
    OSDeclareDefaultStructors(BaldurLight)

public:
    IOReturn setProperties(OSObject *properties) override;
};
OSDefineMetaClassAndStructors(BaldurLight, IOService)

namespace {

using namespace baldur_light;

constexpr uint16_t kObjectDiversity = 0xcda1;                       // of an OSObject's table pointer
constexpr uint32_t kEventType = 12;                                 // kIOHIDEventTypeAmbientLightSensor
constexpr uint32_t kUsagePage = 0xff00, kUsage = 4;                 // Apple's, of its light sensors
constexpr uint32_t kNoLight = ~0u;

uint32_t gLevel;
uint32_t gLight = kNoLight;                                         // lux; read by other threads
uint32_t gSwitch = 1;                                               // of the loop
BaldurLight *gNub;
IOService *gSensor, *gBacklight;
bool gTried, gMissing;
uint32_t gWaited;
char gUuid[37];                                                     // of the built-in display; empty: not known
uint32_t gSamples, gTold, gLines, gNoted;
uint32_t gCalmPercent = 40, gTouched, gChanges;
[[clang::require_constant_initialization]] Teller gTeller;          // not set again by the late initialiser
[[clang::require_constant_initialization]] Calm gCalm;
[[clang::require_constant_initialization]] Loop gLoop;
uint32_t gGiven = kNoLight;                                         // lux macOS has; read by other threads

struct Sensor {uint8_t bytes[BALDUR_LIGHT_INSTANCE_SIZE];};
const OSMetaClass *gSensorClass;
const uint64_t *gApple;                                             // the running class's table
uintptr_t gSlide;
uint64_t gTable[BALDUR_LIGHT_SLOT_COUNT];

class SensorClass final : public OSMetaClass {
public:
    static void *operator new(size_t, void *p) noexcept {return p;}
    SensorClass(const OSMetaClass *super) : OSMetaClass("BaldurLightSensor", super, sizeof(Sensor)) {}
    OSObject *alloc() const override {return nullptr;}
};
alignas(SensorClass) uint8_t gSensorClassAt[sizeof(SensorClass)];

template <typename F> F function(uint64_t va)
{
    return reinterpret_cast<F>(ptrauth_sign_unauthenticated(reinterpret_cast<void *>(va + gSlide), ptrauth_key_function_pointer, 0));
}
template <typename F> F appleSlot(unsigned slot)
{
    return reinterpret_cast<F>(ptrauth_auth_and_resign(reinterpret_cast<void *>(gApple[slot]), ptrauth_key_function_pointer,
                                                       ptrauth_blend_discriminator(&gApple[slot], kBaldurLightDiversity[slot]),
                                                       ptrauth_key_function_pointer, 0));
}
void replace(unsigned slot, void *with)
{
    gTable[slot] = reinterpret_cast<uint64_t>(ptrauth_sign_unauthenticated(ptrauth_strip(with, ptrauth_key_function_pointer), ptrauth_key_function_pointer,
                                                                           ptrauth_blend_discriminator(&gTable[slot], kBaldurLightDiversity[slot])));
}

// ---- Apple's class ----

// IOHIDEvent::ambientLightSensorEvent(time, level, four channels, options). The level is whole lux; no colour is claimed.
OSObject *makeEvent(uint32_t lux)
{
    using Make = OSObject *(*)(uint64_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
    return function<Make>(BALDUR_LIGHT_MAKE_EVENT_VA)(mach_absolute_time(), lux, 0, 0, 0, 0, 0);
}
const OSMetaClass *sensorMetaClass(const void *) {return gSensorClass;}
OSObject *sensorCopyEvent(void *, uint32_t type, OSObject *, IOOptionBits)      // asked when the display wakes
{
    const uint32_t given = __atomic_load_n(&gGiven, __ATOMIC_ACQUIRE), lux = given != kNoLight ? given : __atomic_load_n(&gLight, __ATOMIC_ACQUIRE);
    return type == kEventType && lux != kNoLight ? makeEvent(lux) : nullptr;
}
OSObject *sensorCopyMatchingEvent(void *self, OSDictionary *wanted)
{
    const OSNumber *type = wanted ? OSDynamicCast(OSNumber, wanted->getObject("EventType")) : nullptr;
    return sensorCopyEvent(self, type ? type->unsigned32BitValue() : kEventType, nullptr, 0);
}

const OSMetaClass *findClass(const char *name)
{
    const OSSymbol *symbol = OSSymbol::withCString(name);
    const OSMetaClass *found = symbol ? OSMetaClass::getMetaClassWithName(symbol) : nullptr;
    OSSafeReleaseNULL(symbol);
    return found;
}

// Nothing is called before everything about it has been compared with the table this driver was built with.
const char *adopt(const OSMetaClass **apple)
{
    const OSMetaClass *meta = findClass("IOHIDEventService");
    if (!meta && !OSKextLoadKextWithIdentifier("com.apple.iokit.IOHIDFamily")) meta = findClass("IOHIDEventService");
    if (!meta) return "IOHIDEventService is not there";
    if (meta->getClassSize() != BALDUR_LIGHT_INSTANCE_SIZE) return "IOHIDEventService has another size";
    gSlide = reinterpret_cast<uintptr_t>(meta) - BALDUR_LIGHT_METACLASS_VA;
    if (gSlide & 0x3fff) return "IOHIDEventService is somewhere else";
    gApple = reinterpret_cast<const uint64_t *>(BALDUR_LIGHT_VTABLE_VA + gSlide);
    for (unsigned i = 0; i < BALDUR_LIGHT_SLOT_COUNT; ++i) {
        const uintptr_t at = reinterpret_cast<uintptr_t>(ptrauth_strip(reinterpret_cast<void *>(gApple[i]), ptrauth_key_function_pointer));
        if (at >> 48 != BALDUR_LIGHT_VTABLE_VA >> 48 || at & 3) return "IOHIDEventService's table is not where it should be";
    }
    for (unsigned i = 0; i < BALDUR_LIGHT_SLOT_COUNT; ++i) {
        gTable[i] = reinterpret_cast<uint64_t>(ptrauth_auth_and_resign(
            reinterpret_cast<void *>(gApple[i]), ptrauth_key_function_pointer, ptrauth_blend_discriminator(&gApple[i], kBaldurLightDiversity[i]),
            ptrauth_key_function_pointer, ptrauth_blend_discriminator(&gTable[i], kBaldurLightDiversity[i])));
    }
    replace(BALDUR_LIGHT_SLOT_GET_METACLASS, reinterpret_cast<void *>(&sensorMetaClass));
    replace(BALDUR_LIGHT_SLOT_COPY_EVENT, reinterpret_cast<void *>(&sensorCopyEvent));
    replace(BALDUR_LIGHT_SLOT_COPY_MATCHING, reinterpret_cast<void *>(&sensorCopyMatchingEvent));
    *apple = meta;
    return nullptr;
}

// ---- the services ----

void setText(IOService *service, const char *key, const char *text)
{
    if (OSString *s = OSString::withCString(text)) {
        service->setProperty(key, s);
        s->release();
    }
}

// As BaldurTouch finds it: WindowServer and CoreBrightness know a display's belongings by this text.
bool displayUuidOf(OSDictionary *match, char out[37])
{
    OSIterator *it = match ? IOService::getMatchingServices(match) : nullptr;
    OSSafeReleaseNULL(match);
    bool found = false;
    while (OSObject *o = it && !found ? it->getNextObject() : nullptr) {
        IOService *display = OSDynamicCast(IOService, o);
        if (!display || display->getProperty("external") == kOSBooleanTrue) continue;
        OSObject *value = display->copyProperty("IOMFBUUID");
        const OSString *text = OSDynamicCast(OSString, value);
        if (text && text->getLength() == 36) {
            strlcpy(out, text->getCStringNoCopy(), 37);
            found = true;
        }
        OSSafeReleaseNULL(value);
    }
    OSSafeReleaseNULL(it);
    return found;
}
bool displayUuid(char out[37])
{
    return displayUuidOf(IOService::serviceMatching("IOMobileFramebufferLegacy"), out) ||
           displayUuidOf(IOService::nameMatching("IOMobileFramebuffer"), out);
}

// IOHIDEventService asks its provider for all of this.
bool describe(IOService *nub)
{
    static constexpr struct {const char *key; uint32_t value;} kPair[] = {{"DeviceUsagePage", kUsagePage}, {"DeviceUsage", kUsage}};
    OSDictionary *pair = OSDictionary::withCapacity(2);
    OSArray *pairs = OSArray::withCapacity(1);
    bool good = pair && pairs;
    for (unsigned i = 0; good && i < 2; ++i) {
        OSNumber *n = OSNumber::withNumber(kPair[i].value, 32);
        good = n && pair->setObject(kPair[i].key, n);
        OSSafeReleaseNULL(n);
    }
    good = good && pairs->setObject(pair) && nub->setProperty("DeviceUsagePairs", pairs);
    OSSafeReleaseNULL(pair);
    OSSafeReleaseNULL(pairs);
    nub->setProperty("Built-In", kOSBooleanTrue);
    setText(nub, "Transport", "ADSP");
    setText(nub, "Product", "als");
    setText(nub, "Manufacturer", "Apple");                          // both as on a Mac: what UniXNU-babylon has seen accepted
    static constexpr struct {const char *key; uint32_t value;} kNumbers[] = {{"LocationID", 5}, {"VendorID", 0}, {"ProductID", 0}, {"ReportInterval", 200000}};
    for (const auto &n : kNumbers) nub->setProperty(n.key, n.value, 32);
    return good;
}

IOService *makeSensor()
{
    void *at = OSObject::operator new(sizeof(Sensor));
    if (!at) return nullptr;
    memset(at, 0, sizeof(Sensor));
    function<void (*)(void *, const OSMetaClass *)>(BALDUR_LIGHT_C2_VA)(at, gSensorClass);
    void *table = ptrauth_sign_unauthenticated(static_cast<void *>(gTable), ptrauth_key_cxx_vtable_pointer, ptrauth_blend_discriminator(at, kObjectDiversity));
    memcpy(at, &table, sizeof table);
    IOService *sensor = static_cast<IOService *>(at);
    if (!sensor->init()) return nullptr;                            // left alone, as every half-made one: nobody else has it
    static constexpr struct {const char *key; uint32_t value;} kNumbers[] = {
        {"crgb", 0}, {"Orientation", 1}, {"Placement", 1}, {"ALSSensorType", 7}, {"ALSFastIntegrationTime", 100000}, {"ALSSuperFastIntegrationTime", 99000},
        {"ALSSlowIntegrationTime", 250000}, {"ReportInterval", 200000}};
    for (const auto &n : kNumbers) sensor->setProperty(n.key, n.value, 32);
    sensor->setProperty("Built-In", kOSBooleanTrue);
    sensor->setProperty("Calibrated", kOSBooleanTrue);
    sensor->setProperty("HIDServiceSupport", kOSBooleanTrue);
    if (*gUuid) setText(sensor, "kUSBContainerID", gUuid);
    if (!sensor->attach(gNub)) return nullptr;
    if (!sensor->start(gNub)) {                                     // it registers itself for matching
        sensor->detach(gNub);
        return nullptr;
    }
    BL_LOG("macOS has a light sensor now, %s", *gUuid ? "belonging to the built-in display" : "but the display told no UUID: built-in only by its flag");
    return sensor;
}

// Once, with the first value: no light sensor, no switch in the settings.
void publish(uint32_t level)
{
    const OSMetaClass *apple = nullptr;
    const char *const wrong = level == 2 ? adopt(&apple) : nullptr;
    if (wrong) {
        BL_LOG("off: %s; this macOS is not the one the driver was built for", wrong);
        return;
    }
    void *handle = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!handle) return BL_LOG("off: no class can be registered");
    baldur_light_meta_init();
    if (apple) gSensorClass = new (gSensorClassAt) SensorClass(apple);
    if (OSMetaClass::postModLoad(handle) != kOSReturnSuccess) return BL_LOG("off: the class was not taken");
    IOService *platform = IOService::getPlatform();
    BaldurLight *nub = OSTypeAlloc(BaldurLight);
    if (!nub || !nub->init() || !describe(nub) || !platform || !nub->attach(platform)) return BL_LOG("off: no service");
    if (!nub->start(platform)) {
        nub->detach(platform);
        return BL_LOG("off: the service did not start");
    }
    gNub = nub;
    if (level == 3) {
        nub->setProperty("BaldurAutoBrightness", 1u, 32);
        nub->registerService();
        BL_LOG("our own loop sets the brightness; BaldurAutoBrightness on service BaldurLight switches it");
    } else if (!(gSensor = makeSensor())) {
        BL_LOG("off: IOHIDEventService did not start");
    }
}

void tell(uint32_t lux)
{
    OSObject *event = makeEvent(lux);
    if (!event) return;
    gSensor->setProperty("CurrentLux", lux, 32);
    appleSlot<void (*)(void *, OSObject *, IOOptionBits)>(BALDUR_LIGHT_SLOT_DISPATCH)(gSensor, event, 0);
    event->release();
    if (++gTold == 1) BL_LOG("macOS was told %u lux", lux);
    if (__atomic_exchange_n(&gGiven, lux, __ATOMIC_ACQ_REL) != lux && gChanges++ % 50 == 49) BL_LOG("%u changes told, of %u values", gChanges, gSamples);
}

// ---- our own loop ----

uint32_t shown()                                                    // millinits, as the backlight driver tells macOS; 0: not known
{
    if (!gBacklight) {
        OSDictionary *match = IOService::serviceMatching("AppleARMBacklight");
        OSIterator *it = match ? IOService::getMatchingServices(match) : nullptr;
        OSSafeReleaseNULL(match);
        gBacklight = it ? OSDynamicCast(IOService, it->getNextObject()) : nullptr;
        if (gBacklight) gBacklight->retain();
        OSSafeReleaseNULL(it);
    }
    OSObject *all = gBacklight ? gBacklight->copyProperty("IODisplayParameters") : nullptr;
    const OSDictionary *parameters = OSDynamicCast(OSDictionary, all);
    const OSDictionary *range = parameters ? OSDynamicCast(OSDictionary, parameters->getObject("BrightnessMilliNits")) : nullptr;
    const OSNumber *value = range ? OSDynamicCast(OSNumber, range->getObject("value")) : nullptr;
    const uint32_t millinits = value ? value->unsigned32BitValue() : 0;
    OSSafeReleaseNULL(all);
    return millinits;
}
void show(uint32_t millinits)
{
    OSDictionary *wish = OSDictionary::withCapacity(1);
    OSNumber *nits = OSNumber::withNumber(uint64_t(millinits) * 65536 / 1000, 32);
    if (wish && nits && wish->setObject("brightness-nits", nits)) (void)gBacklight->setProperties(wish);
    OSSafeReleaseNULL(wish);
    OSSafeReleaseNULL(nits);
}
bool follow(uint32_t lux, uint64_t ms)                              // true: again soon
{
    const uint32_t before = __atomic_load_n(&gSwitch, __ATOMIC_ACQUIRE) ? shown() : 0;
    if (!before) {
        if (!gBacklight && !gMissing) {
            gMissing = true;
            BL_LOG("no backlight service yet, or the switch is off: the loop waits");
        }
        gLoop.pause();
        return false;
    }
    const uint32_t wishes = gLoop.wishes, next = gLoop.step(lux, before, ms);
    if (gLoop.wishes != wishes && gLoop.wishes <= 20) BL_LOG("the user wants %u millinits at %u lux: the curve times %u/1024 from now on", before, lux, gLoop.bend());
    if (next) {
        show(next);
        gLoop.set(shown());
    }
    return gLoop.moving();
}

}  // namespace

IOReturn BaldurLight::setProperties(OSObject *properties)
{
    const OSDictionary *dictionary = OSDynamicCast(OSDictionary, properties);
    const OSNumber *on = dictionary ? OSDynamicCast(OSNumber, dictionary->getObject("BaldurAutoBrightness")) : nullptr;
    if (!on || gLevel != 3) return kIOReturnUnsupported;
    if (on->unsigned32BitValue() > 1) return kIOReturnBadArgument;
    __atomic_store_n(&gSwitch, on->unsigned32BitValue(), __ATOMIC_RELEASE);
    setProperty("BaldurAutoBrightness", on->unsigned32BitValue(), 32);
    return kIOReturnSuccess;
}

extern "C" uint32_t baldur_light_level(void)
{
    uint32_t level = 0;
    gLevel = PE_parse_boot_argn("baldur-light", &level, sizeof level) && level <= 3 ? level : 0;
    uint32_t calm = 0;
    if (gLevel == 2 && PE_parse_boot_argn("baldur-light-calm", &calm, sizeof calm)) gCalmPercent = calm <= 90 ? calm : 90;
    return gLevel;
}

extern "C" void baldur_light_touched(void)                         // BaldurTouch.cpp: a finger is on the glass
{
    __atomic_store_n(&gTouched, 1u, __ATOMIC_RELEASE);
}

extern "C" void baldur_light_sample(int32_t millilux)
{
    if (millilux < 0 || uint32_t(millilux) / 1000 > kMostLux) return;
    const uint32_t lux = (uint32_t(millilux) + 500) / 1000;
    __atomic_store_n(&gLight, lux, __ATOMIC_RELEASE);
    if (!gSamples++) BL_LOG("first value: %d.%03d lux", millilux / 1000, millilux % 1000);
    else if (gLines < 60 && (lux > gNoted * 2 + 10 || lux * 2 + 10 < gNoted)) BL_LOG("%u lux after %u values", lux, (++gLines, gSamples));
    else return;
    gNoted = lux;
}

extern "C" uint32_t baldur_light_tick(uint64_t ms, bool on)
{
    constexpr uint32_t kRest = 500, kRamp = 30;
    if (!on) {                                                      // the screen is dark, the stream ends: what it said is no longer true
        __atomic_store_n(&gLight, kNoLight, __ATOMIC_RELEASE);
        __atomic_store_n(&gGiven, kNoLight, __ATOMIC_RELEASE);
        gTeller.forget();
        gCalm.forget();
        gLoop.pause();
        return kRest;
    }
    const uint32_t lux = gLight;
    if (gLevel < 2 || lux == kNoLight) return kRest;
    if (!gTried) {
        if (gLevel == 2 && !displayUuid(gUuid) && ++gWaited < 40) return kRest;     // 20 s for the display, as BaldurTouch
        gTried = true;
        publish(gLevel);
    }
    if (gSensor) {
        const uint32_t calm = gCalm.step(lux, ms, gCalmPercent, __atomic_exchange_n(&gTouched, 0u, __ATOMIC_ACQ_REL) != 0);
        if (gTeller.due(calm, ms)) tell(calm);
    }
    return gLevel == 3 && gNub && follow(lux, ms) ? kRamp : kRest;
}

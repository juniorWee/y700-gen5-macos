// SPDX-License-Identifier: BSD-2-Clause-Patent
// BaldurLight.cpp as it is, one boot argument per run: light_host LEVEL [wrong]. Level 2 takes over the table of a class that stands for
// Apple's; level 3 drives a backlight that rounds as ours does.
#include "mock_light.h"
#include <stdlib.h>
#define CHECK(x) ((x) ? (void)0 : (printf("%s:%d: %s\n", __FILE__, __LINE__, #x), exit(1)))

struct Event : OSObject {uint32_t lux;};
struct IOHIDEventService : IOService {
    std::vector<uint32_t> told;
    bool start(IOService *p) override {CHECK(p == provider && getMetaClass()); registered = true; return true;}
    virtual OSObject *copyEvent(uint32_t, OSObject *, IOOptionBits) {return nullptr;}           // 8
    virtual void dispatchEvent(OSObject *event, IOOptionBits) {told.push_back(static_cast<Event *>(event)->lux);}
    virtual OSObject *copyMatchingEvent(OSDictionary *) {return nullptr;}                       // 10
    virtual void last() {}
};
struct AppleClass : OSMetaClass {using OSMetaClass::OSMetaClass; OSObject *alloc() const override {return nullptr;}};
bool gWrong;
const OSMetaClass *appleClass()
{
    alignas(0x4000) static uint8_t at[sizeof(AppleClass)];
    static const OSMetaClass *made = new (at) AppleClass("IOHIDEventService", nullptr, unsigned(sizeof(IOHIDEventService)) + gWrong);
    return made;
}
IOHIDEventService gPattern;
IOHIDEventService *gMade;
void construct(void *at, const OSMetaClass *meta) {CHECK(meta && !strcmp(meta->name, "BaldurLightSensor")); gMade = new (at) IOHIDEventService;}
OSObject *event(uint64_t time, uint32_t lux, uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t options)
{
    CHECK(time && !a && !b && !c && !d && !options);
    Event *e = new Event;
    e->lux = lux;
    return e;
}
#define BALDUR_LIGHT_METACLASS_VA reinterpret_cast<uintptr_t>(appleClass())
#define BALDUR_LIGHT_C2_VA reinterpret_cast<uint64_t>(&construct)
#define BALDUR_LIGHT_MAKE_EVENT_VA reinterpret_cast<uint64_t>(&event)
#define BALDUR_LIGHT_VTABLE_VA (*reinterpret_cast<uint64_t *>(&gPattern))
#define BALDUR_LIGHT_INSTANCE_SIZE sizeof(IOHIDEventService)
#define BALDUR_LIGHT_SLOT_COUNT 12u
#define BALDUR_LIGHT_SLOT_GET_METACLASS 2u
#define BALDUR_LIGHT_SLOT_COPY_EVENT 8u
#define BALDUR_LIGHT_SLOT_DISPATCH 9u
#define BALDUR_LIGHT_SLOT_COPY_MATCHING 10u
static const uint16_t kBaldurLightDiversity[12] = {};
#include "../BaldurLight.cpp"

OSBoolean gTrue;
OSBoolean *const kOSBooleanTrue = &gTrue;
kmod_info_t g_kernel_kmod_info = {"k"};
void baldur_light_meta_init(void) {}
const OSMetaClass *OSMetaClass::getMetaClassWithName(const OSSymbol *s) {return s->s == "IOHIDEventService" ? appleClass() : nullptr;}
uint32_t gArgument, gCalmArgument;                                 // the calm one: 0 unless it is what is tested
bool PE_parse_boot_argn(const char *name, void *value, int bytes)
{
    CHECK(bytes == 4);
    if (!strcmp(name, "baldur-light-calm")) return gCalmArgument != 99 && (memcpy(value, &gCalmArgument, 4), true);
    CHECK(!strcmp(name, "baldur-light"));
    memcpy(value, &gArgument, 4);
    return gArgument != 0;
}
std::string gLog;
void IOLog(const char *format, ...)
{
    char line[300];
    va_list list;
    va_start(list, format);
    vsnprintf(line, sizeof line, format, list);
    va_end(list);
    gLog += line;
    if (getenv("SHOW")) printf("%s", line);
}
bool said(const char *what) {return gLog.find(what) != std::string::npos;}

struct Backlight : IOService {
    uint32_t code = 500, writes = 0;                                // 170 millinits each
    Backlight() {publish();}
    void publish()
    {
        OSDictionary *all = new OSDictionary, *range = new OSDictionary;
        range->setObject("value", OSNumber::withNumber(code * 170, 32));
        all->setObject("BrightnessMilliNits", range);
        setProperty("IODisplayParameters", all);
    }
    IOReturn setProperties(OSObject *o) override
    {
        const uint64_t nits = static_cast<OSNumber *>(static_cast<OSDictionary *>(o)->getObject("brightness-nits"))->v;
        code = uint32_t(nits * 1000 / 65536 / 170);
        ++writes;
        publish();
        return 0;
    }
} gScreen;
IOService gDisplay;
OSIterator *IOService::getMatchingServices(OSDictionary *match)
{
    const std::string &name = static_cast<OSString *>(match->getObject("class"))->s;
    OSIterator *it = new OSIterator;
    if (name == "AppleARMBacklight") it->all.push_back(&gScreen);
    if (name == "IOMobileFramebufferLegacy") it->all.push_back(&gDisplay);
    return it;
}

int main(int argc, char **argv)
{
    CHECK(argc >= 2);
    gArgument = uint32_t(atoi(argv[1]));
    const bool calm = argc > 2 && !strcmp(argv[2], "calm");         // level 2 as it is without the second argument
    if (calm) gCalmArgument = 99;
    gWrong = argc > 2 && !calm;
    const uint32_t level = baldur_light_level();
    CHECK(level == (gArgument <= 3 ? gArgument : 0));
    uint64_t ms = 100000;
    CHECK(baldur_light_tick(ms, false) == 500 && baldur_light_tick(ms, true) == 500 && !gTried);    // nothing before the first value
    baldur_light_sample(-5);
    baldur_light_sample(INT32_MAX);
    baldur_light_sample(100400);
    CHECK(gLight == 100 && said("first value: 100.400 lux"));
    if (level == 2 && !gWrong) {                                    // the display comes later
        for (int i = 0; i < 10; ++i) CHECK(baldur_light_tick(ms += 500, true) == 500 && !gTried && !gMade);
        gDisplay.setProperty("IOMFBUUID", OSString::withCString("01234567-89AB-CDEF-0123-456789ABCDEF"));
    }
    if (level < 2 || gWrong) {
        for (int i = 0; i < 1000; ++i) baldur_light_sample(i % 2 ? 1000 : 900000), baldur_light_tick(ms += 100, true);
        CHECK(!gMade && !gSensor && !gNub && !gScreen.writes && (gWrong ? said("off: IOHIDEventService has another size") : !said("off")));
        CHECK(gLines <= 60);
    } else if (level == 2) {
        CHECK(baldur_light_tick(ms, true) == 500 && gMade && gSensor == gMade && gMade->registered && gMade->provider == gNub && !gNub->registered);
        CHECK(!strcmp(gSensor->getMetaClass()->name, "BaldurLightSensor") && gMade->told == std::vector<uint32_t>{100} && !gScreen.writes);
        CHECK(static_cast<OSString *>(gSensor->getProperty("kUSBContainerID"))->s[7] == '7' && gSensor->getProperty("Built-In") == kOSBooleanTrue);
        CHECK(static_cast<OSArray *>(gNub->getProperty("DeviceUsagePairs"))->all.size() == 1);
        IOHIDEventService *volatile through = gMade;                // the table, not what the compiler knows
        CHECK(static_cast<Event *>(through->copyEvent(12, nullptr, 0))->lux == 100 && !through->copyEvent(3, nullptr, 0));
        CHECK(static_cast<Event *>(through->copyMatchingEvent(nullptr))->lux == 100);
        baldur_light_sample(250000);
        (void)baldur_light_tick(ms + 50, true);
        CHECK(gMade->told.size() == 1);
        if (calm) for (int i = 0; i < 16; ++i) (void)baldur_light_tick(ms += 100, true);
        (void)baldur_light_tick(ms += 100, true);
        CHECK(gMade->told.size() == 2 && gMade->told.back() == 250);
        for (int i = 0; i < 100; ++i) (void)baldur_light_tick(ms += 100, true);
        CHECK(gMade->told.size() == 7);                             // repeated every two seconds
        if (calm) {
            gMade->told.clear();
            const auto last = [&] {return gMade->told.empty() ? 0 : gMade->told.back();};
            const auto wait = [&](unsigned times) {for (unsigned i = 0; i < times; ++i) (void)baldur_light_tick(ms += 100, true);};
            for (int i = 0; i < 300; ++i) baldur_light_sample(i % 3 ? 210000 : 300000), wait(1);        // near enough to 250
            CHECK(last() == 250 && gMade->told.size() == 15 && static_cast<Event *>(through->copyEvent(12, nullptr, 0))->lux == 250);
            baldur_light_sample(20000);
            for (int i = 0; i < 100; ++i) baldur_light_touched(), wait(1);                              // a hand over the glass
            CHECK(last() == 250 && static_cast<Event *>(through->copyEvent(12, nullptr, 0))->lux == 250);
            baldur_light_sample(250000);
            wait(50);
            CHECK(last() == 250);
            baldur_light_sample(20000);
            wait(29);
            CHECK(last() == 250);
            wait(5);
            CHECK(last() == 20 && static_cast<Event *>(through->copyEvent(12, nullptr, 0))->lux == 20);
        }
        (void)baldur_light_tick(ms, false);
        CHECK(!through->copyEvent(12, nullptr, 0));                 // dark: it knows nothing
        if (calm) {
            baldur_light_sample(900000);
            (void)baldur_light_tick(ms += 500, true);
            CHECK(gMade->told.back() == 900);                       // lit again: at once what it is now
        }
    } else {
        CHECK(baldur_light_tick(ms, true) == 30 && gNub && gNub->registered && !gMade);         // 85 nits, the curve wants 100
        for (int i = 0; i < 100; ++i) (void)baldur_light_tick(ms += 30, true);
        CHECK(gScreen.code == 100000 / 170);
        const uint32_t writes = gScreen.writes;
        (void)baldur_light_tick(ms += 30, false);
        gScreen.code = 1000;
        gScreen.publish();
        for (int i = 0; i < 100; ++i) CHECK(baldur_light_tick(ms += 500, false) == 500);
        CHECK(gScreen.writes == writes);                            // a dark screen stays dark
        OSDictionary off;
        off.setObject("BaldurAutoBrightness", OSNumber::withNumber(0, 32));
        CHECK(gNub->setProperties(&off) == kIOReturnSuccess);
        baldur_light_sample(100000);
        for (int i = 0; i < 100; ++i) CHECK(baldur_light_tick(ms += 500, true) == 500);
        CHECK(gScreen.writes == writes && gScreen.code == 1000);
        off.setObject("BaldurAutoBrightness", OSNumber::withNumber(1, 32));
        CHECK(gNub->setProperties(&off) == kIOReturnSuccess);
        for (int i = 0; i < 200; ++i) (void)baldur_light_tick(ms += 30, true);
        CHECK(gScreen.code == 100000 / 170);
        gScreen.code = 300;                                         // the slider
        gScreen.publish();
        for (int i = 0; i < 200; ++i) (void)baldur_light_tick(ms += 30, true);
        CHECK(gScreen.code == 300 && said("the user wants 51000 millinits at 100 lux: the curve times 522/1024"));
    }
    printf("light, level %u%s: passed\n", gArgument, gWrong ? ", another macOS" : "");
}

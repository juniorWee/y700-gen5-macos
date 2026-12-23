// The real BaldurButtons.cpp against a made-up PMIC arbiter, power-on block and GPIO.
#include "hostkit.h"
#include "BaldurPlatform.h"
#include "BaldurHidDevice.h"
#include <string>
#include <vector>
static uint8_t gCore[0x3000], gMap[0x8000], gOwners[0x8000], gObs[0x20], gPin[0x1000];
static uint8_t gLevels, gType = 0x01, gSubtype = 0x09; static bool gUp, gPmicDead; static unsigned gPinWrites; static uint64_t gClassAt; static unsigned gFail;
static const unsigned kMine = 277;
uint8_t *host_map(uint64_t base, uint64_t size)
{
    if (base == 0x0c400000 && size == 0x3000) return gCore;
    if (base == 0x0c403000 && size == 0x8000) return gMap;
    if (base == 0x0c42a000 && size == 0x8000) return gOwners;
    if (base == 0x0c4c0000 + 0x20 * kMine && size == 0x20) return gObs;
    if (base == 0x0f165000 && size == 0x1000) return gPin;
    printf("mapping of %#llx?\n", base); exit(1);
}
uint32_t host_rd(volatile uint8_t *at)
{
    if (at == gPin + 4) return gUp ? 0 : 1;        // low while pressed
    return *(volatile uint32_t *)at;
}
void host_wr(volatile uint8_t *at, uint32_t value)
{
    if (at == gPin) { ++gPinWrites; CHECK(value == (*(uint32_t *)gPin | 3)); *(uint32_t *)gPin = value; return; }
    CHECK(at == gObs);                             // the only other register this driver may write: its observer channel's command
    CHECK((value & ~0xff0u) == 1u << 27);          // a read of one byte, nothing else
    const uint8_t reg = uint8_t(value >> 4);
    CHECK(reg == 0x04 || reg == 0x05 || reg == 0x10);
    *(uint32_t *)(gObs + 0x08) = gPmicDead ? 3 : 1;
    *(uint32_t *)(gObs + 0x18) = reg == 0x04 ? gType : reg == 0x05 ? gSubtype : gLevels;
}
const OSMetaClass *OSMetaClass::getMetaClassWithName(const OSSymbol *) { static OSMetaClass c; return mach_absolute_time() >= gClassAt ? &c : nullptr; }
struct Report { double at; uint8_t keys; }; static std::vector<Report> gReports; static bool gMade;
extern "C" IOService *baldur_hid_create_device(IOService *, const BaldurHidConfig *c)
{
    CHECK(c->reportDescriptorLen == 27 && c->primaryUsagePage == 0x0c); gMade = true; static IOService s; return &s;
}
extern "C" IOReturn baldur_hid_handle_report(IOService *, IOMemoryDescriptor *d, uint32_t, IOOptionBits)
{
    if (gFail) { --gFail; return -1; }
    gReports.push_back({double(mach_absolute_time() - 1000000000ull) / 1e6, *static_cast<uint8_t *>(static_cast<IOBufferMemoryDescriptor *>(d)->getBytesNoCopy())});
    return 0;
}
static unsigned gTaps;
static void show() { for (auto &r : gReports) printf("   report %8.0f ms %#x\n", r.at, r.keys); }
int main(int argc, char **argv)
{
    const std::string what = argc > 1 ? argv[1] : "normal"; host_begin("main");
    *(uint32_t *)gCore = 0x80010000; *(uint32_t *)(gCore + 4) = 1 << 20 | 700;
    for (unsigned n = 0; n < 700; ++n) { ((uint32_t *)gMap)[n] = n ? 0x80000000u | (0x100 + n) : 0; ((uint32_t *)gOwners)[n] = n % 5; }
    ((uint32_t *)gMap)[90] = 0x013; ((uint32_t *)gOwners)[90] = 3;         // another owner's channel of the same block comes first
    ((uint32_t *)gMap)[kMine] = 0x80000013u; ((uint32_t *)gOwners)[kMine] = 0;
    *(uint32_t *)gPin = what == "pinused" ? 0x204 : 0x0;
    gClassAt = mach_absolute_time() + (what == "noclass" ? 1000000ull : 12ull) * 1000000000ull;
    if (what == "wrongblock") gSubtype = 0x0b;
    if (what == "stuck") gLevels = 0x80;
    baldur_platform_buttons(what == "level1" ? 1 : 2);
    IOSleep(5000); CHECK(!gMade);
    IOSleep(what == "noclass" ? 30000 : 10000);
    if (what == "level1") { CHECK(!gPinWrites && !gMade); gLevels = 0x80; IOSleep(300); gLevels = 0; IOSleep(300); CHECK(host_count("buttons: power down") == 1 && gReports.empty() && !gPinWrites); printf("OK level1\n"); return 0; }
    CHECK(gMade && gPinWrites == (what == "pinused" ? 0u : 1u));
    const double t0 = double(mach_absolute_time() - 1000000000ull) / 1e6;
    if (what == "wrongblock") { gLevels = 0xc0; gUp = true; IOSleep(300); CHECK(gReports.size() == 1 && gReports[0].keys == 2); printf("OK wrongblock\n"); return 0; }
    if (what == "stuck") { IOSleep(1000); CHECK(gReports.empty()); gLevels = 0; IOSleep(200); CHECK(gReports.empty()); gLevels = 0x80; IOSleep(1500); CHECK(gReports.size() == 1 && gReports[0].keys == 1); printf("OK stuck\n"); return 0; }
    // a tap of the power key is the screen's, macOS hears nothing of it
    gLevels = 0x80; IOSleep(90); gLevels = 0; IOSleep(1000); show();
    CHECK(gReports.empty() && gTaps == 1);
    gReports.clear();
    // volume down is the PMIC's resin input, volume up the GPIO, both released at once
    gLevels = 0x40; IOSleep(100); gLevels = 0; IOSleep(200); gUp = true; IOSleep(100); gUp = false; IOSleep(200); show();
    if (what == "pinused") CHECK(gReports.size() == 2 && gReports[0].keys == 4 && host_count("volume up is OFF") == 1);
    else CHECK(gReports.size() == 4 && gReports[0].keys == 4 && gReports[1].keys == 0 && gReports[2].keys == 2 && gReports[3].keys == 0 && gReports[1].at - gReports[0].at < 160);
    gReports.clear();
    // bouncing contacts: one press
    if (what != "pinused") { for (int i = 0; i < 6; ++i) { gUp = !gUp; IOSleep(4); } gUp = true; IOSleep(200); gUp = false; IOSleep(200); show(); CHECK(gReports.size() == 2); gReports.clear(); }
    // held for three seconds: released when it is released
    gLevels = 0x80; IOSleep(3000); CHECK(gReports.size() == 1); gLevels = 0; IOSleep(100); CHECK(gReports.size() == 2 && gReports[1].keys == 0); gReports.clear();
    // macOS refuses reports for a while: the release still arrives
    gLevels = 0x40; IOSleep(100); CHECK(gReports.size() == 1); gFail = 8; gLevels = 0; IOSleep(400); CHECK(gReports.size() == 2 && gReports[1].keys == 0); CHECK(host_count("report error") == 5); gReports.clear();
    // the PMIC stops answering with a key down: the key comes up, the other keys go on
    gLevels = 0x80; IOSleep(1500); CHECK(gReports.size() == 1); gPmicDead = true; IOSleep(5000); show();
    CHECK(gReports.size() == 2 && gReports[1].keys == 0 && host_count("no longer answers") == 1);
    printf("OK %s\n", what.c_str()); return 0;
}

// BaldurBacklight's and BaldurScreen's halves: the panel is not part of this test.
void baldur_platform_screen_on(void) {}
bool baldur_platform_screen_key(void) { ++gTaps; return false; }
bool baldur_platform_screen_wake_asked(void) { return false; }

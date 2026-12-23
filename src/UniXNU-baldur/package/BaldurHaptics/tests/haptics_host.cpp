// SPDX-License-Identifier: BSD-2-Clause-Patent
// The whole driver but for the bus registers, against a model of two AW86937: what plays, how strong, for how long, and what happens when a
// transfer fails, a chip loses its supply or does not stop. SHOW=1 prints the driver's log.
#include "../BaldurHaptics.cpp"
#include <functional>
#include <math.h>
#include <stdlib.h>
#include <vector>

#define CHECK(x) ((x) ? (void)0 : (printf("%s:%d: %s\n", __FILE__, __LINE__, #x), exit(1)))

uint64_t gNowUs;
kmod_info_t g_kernel_kmod_info = {"k"};
extern "C" void baldur_haptics_meta_init(void) {}

struct Played {uint64_t at; unsigned motor; uint8_t wave, gain;};
std::vector<Played> gPlayed;
struct Model {
    uint8_t reg[128], memory[0x2000];
    unsigned pointer = 0;
    bool resetLow = true, stuck = false, deaf = false;
    uint64_t busyUntil = 0, wokeAt = 0;
    void forget()
    {
        memset(reg, 0, sizeof reg);
        memset(memory, 0xa5, sizeof memory);
        reg[kId] = 0x93, reg[kId + 1] = 0x70, reg[kRevision] = 1, reg[kPlay1] = 0x1f, reg[kPlay2] = 0x80, reg[kLoops] = 0xf0, reg[kEvents] = 0x20;
        busyUntil = 0;
    }
    bool playing() const {return gNowUs < busyUntil;}
    void put(unsigned m, uint8_t r, uint8_t v)
    {
        CHECK(r < 128);
        if (r == kReset) {
            if (v == 0xaa) forget();
            return;
        }
        if (r == kMemory) {
            CHECK(reg[kSystem3] & kMemoryOpen);
            CHECK(pointer < sizeof memory);
            memory[pointer++] = v;
            return;
        }
        if (r >= kUnderVoltage && r != kLock && r != kUnderVoltage + 1) CHECK(reg[kLock] == 0x7d);
        reg[r] = v;
        if (r == kMemoryAddress + 1) pointer = unsigned(reg[kMemoryAddress] << 8 | v);
        if (r == kSystem3 && v & kStandby && !stuck) busyUntil = 0;
        if (r != kPlay4 || !(v & kGo)) return;
        const uint8_t mode = reg[kPlay3] & kModeBits;
        if (mode == kStopMode) {
            if (!stuck) busyUntil = 0;
            return;
        }
        CHECK(mode == 0);                                       // never a mode that goes on by itself
        CHECK(!(reg[kSystem3] & kMemoryOpen) && !reg[kLock]);
        CHECK((reg[kPlay1] & 0x1f) <= 0x0f && reg[kPlay2] <= 0x80);
        CHECK(!(reg[kLoops] & 0xf0) && !reg[kWave2]);
        const uint8_t wave = reg[kWave1];
        CHECK(wave >= 1 && wave <= kWaves);
        const uint8_t *entry = memory + (reg[kBaseHigh] << 8 | reg[kBaseLow]) + 1 + 4 * (wave - 1);
        const unsigned begin = unsigned(entry[0] << 8 | entry[1]), end = unsigned(entry[2] << 8 | entry[3]);
        CHECK(begin > 0x800 && end > begin && end < 0x1000);
        busyUntil = stuck ? ~0ull : gNowUs + (end - begin + 1) * 1000 / 24;
        gPlayed.push_back({gNowUs, m, wave, reg[kPlay2]});
    }
    uint8_t take(uint8_t r)
    {
        if (r == kMemory) return memory[pointer++];
        if (r == kState) return playing() ? 7 : 0;
        const uint8_t v = reg[r];
        if (r == kEvents) reg[r] = 0;
        return v;
    }
};
Model gModel[2];
int gFailAt = -1, gTransfers;
bool gBusBroken;

int HapticsBus::open(bool change)
{
    for (Model &m : gModel) m.forget();
    if (!change) gModel[Left].resetLow = false;
    return gBusBroken ? -110 : 0;
}
bool HapticsBus::awake(unsigned m) const {return !gModel[m].resetLow;}
void HapticsBus::quiet(unsigned m)
{
    gModel[m].resetLow = true;
    gModel[m].forget();
}
void HapticsBus::restart(unsigned m)
{
    quiet(m);
    passed(12000);
    gModel[m].resetLow = false;
}
void HapticsBus::wait(unsigned us) {passed(us);}
static Model *reach(uint8_t address, unsigned bytes, int *error)
{
    passed(bytes * 23 + 10);
    CHECK(address == 0x5a || address == 0x5b);
    Model *m = &gModel[address - 0x5a];
    *error = gTransfers++ == gFailAt || m->resetLow || m->deaf ? -5 : 0;
    return *error ? nullptr : m;
}
int HapticsBus::write(uint8_t address, const uint8_t *bytes, unsigned n)
{
    int error;
    Model *m = reach(address, 1 + n, &error);
    for (unsigned i = 1; m && i < n; ++i) m->put(address - 0x5a, uint8_t(bytes[0] == kMemory ? kMemory : bytes[0] + i - 1), bytes[i]);
    return error;
}
int HapticsBus::read(uint8_t address, uint8_t reg, uint8_t *bytes, unsigned n)
{
    int error;
    Model *m = reach(address, 3 + n, &error);
    for (unsigned i = 0; m && i < n; ++i) bytes[i] = m->take(uint8_t(reg == kMemory ? kMemory : reg + i));
    return error;
}

// No motor may ever play longer than this.
void passed(uint64_t us)
{
    for (; us; --us) {
        ++gNowUs;
        for (Model &m : gModel) if (m.stuck && m.playing()) CHECK(gNowUs - gPlayed.back().at < 100000);
    }
}

std::map<std::string, uint32_t> gArguments;
bool PE_parse_boot_argn(const char *name, void *value, int bytes)
{
    CHECK(bytes == 4);
    if (!gArguments.count(name)) return false;
    memcpy(value, &gArguments[name], 4);
    return true;
}
std::string gLog;
void IOLog(const char *format, ...)
{
    char line[400];
    va_list list;
    va_start(list, format);
    vsnprintf(line, sizeof line, format, list);
    va_end(list);
    gLog += line;
    if (getenv("SHOW")) printf("%10.3f ms %s", double(gNowUs) / 1000, line);
}
void IOLockLock(IOLock *l) {CHECK(!l->held++);}
void IOLockUnlock(IOLock *l) {CHECK(!--l->held);}
PowerHandler gPower;
IONotifier *registerPrioritySleepWakeInterest(PowerHandler handler, void *) {static IONotifier n; gPower = handler; return &n;}
kern_return_t kernel_thread_start(thread_continue_t f, void *p, thread_t *) {f(p, 0); return 0;}

std::vector<std::function<void()>> gScript;
size_t gStep;
int IOLockSleep(IOLock *l, void *, int)
{
    CHECK(--l->held == 0);
    if (gStep < gScript.size()) gScript[gStep++]();
    else gPower(nullptr, nullptr, kIOMessageSystemWillRestart, nullptr, nullptr, 0);
    ++l->held;
    return 0;
}

void fresh()                                                     // as after a start of the tablet
{
    gStarted = gLevel = gWish = gOpen = gClosing = 0;
    gStrength = 2;
    gBudget = {};
    memset(&gCount, 0, sizeof gCount);
    for (unsigned m = 0; m < 2; ++m) {
        gReady[m] = false, gRepaired[m] = 0;
        gModel[m].stuck = gModel[m].deaf = false, gModel[m].resetLow = true;
    }
    gArguments = {{"baldur-haptics", 2}};
    gLog.clear();
    gScript.clear();
    gPlayed.clear();
    gStep = 0;
    gFailAt = -1;
    gTransfers = 0;
    gBusBroken = false;
    gNowUs = 1000000;
}
bool said(const char *what) {return gLog.find(what) != std::string::npos;}
IOReturn tell(const char *key, uint32_t value)
{
    static BaldurHaptics service;
    OSDictionary d;
    OSNumber n(value);
    d.all[key] = &n;
    return service.setProperties(&d);
}

void waves()
{
    unsigned at = kHeader;
    CHECK(kBank.bytes[0] == 0x82);
    double x = 0, v = 0, most = 0;                              // a motor of 170 Hz, Q 12, driven by wave 1
    for (unsigned w = 0; w < kWaves; ++w) {
        const Shape &s = kShapes[w];
        double squares = 0;
        for (unsigned i = 0; i < s.length(); ++i) {
            const double pure = kPeak * sin(2 * M_PI * i / kPeriod) * (i < s.drive ? 1 : -double(s.strength) / 64);
            const int8_t is = int8_t(kBank.bytes[at++]);
            CHECK(fabs(pure - is) <= 0.51);
            squares += is * is;
        }
        CHECK(abs(int8_t(kBank.bytes[at - 1])) < 16);           // ends near zero: no crack
        const double volts = 8.5 / 128, rated = squares * volts * volts / 1.0 / 24 * 1000;
        CHECK(fabs(rated - kBank.heatUs[w]) < rated * 0.01);
        printf("wave %u: %.1f ms, as warm as %.0f ms at the rated voltage\n", w + 1, s.length() / 24.0, rated / 1000);
    }
    CHECK(at == sizeof kBank.bytes);
    const double w0 = 2 * M_PI * 170, dt = 1 / 24000.0 / 8;
    double atEnd = 0;
    for (unsigned i = 0; i < 8 * 282; ++i) {
        const double u = int8_t(kBank.bytes[kHeader + i / 8]) / 120.0;
        v += (u * w0 * w0 - w0 / 12 * v - w0 * w0 * x) * dt;
        x += v * dt;
        atEnd = hypot(x, v / w0);
        most = fmax(most, atEnd);
    }
    printf("wave 1 on a model motor: %.0f %% of the swing is left at its end\n", 100 * atEnd / most);
    CHECK(atEnd < 0.25 * most);
}

int main()
{
    waves();

    fresh();                                                    // level 0, no argument, twice
    gArguments.clear();
    baldur_haptics_start();
    gArguments = {{"baldur-haptics", 0}};
    baldur_haptics_start();
    CHECK(gLog.empty() && !gTransfers && !gPower && !baldur_haptics_click(1));

    fresh();                                                    // level 1: looks, writes nothing
    gArguments["baldur-haptics"] = 1;
    baldur_haptics_start();
    CHECK(said("right motor (0x5a): held in reset, not asked") && said("left motor (0x5b): id 0x9370 revision 0x1 (0), an AW86937"));
    CHECK(gTransfers == 1 && !gPower && gPlayed.empty() && !baldur_haptics_click(1));

    fresh();                                                    // no bus
    gBusBroken = true;
    baldur_haptics_start();
    CHECK(said("no bus (-110)") && !gTransfers && !baldur_haptics_click(1));

    fresh();                                                    // the test at the start, then clicks from both sides
    gArguments["baldur-haptics-test"] = 1;
    std::vector<uint64_t> asked;
    auto click = [&](uint32_t kind) {asked.push_back(gNowUs); CHECK(tell("BaldurClick", kind) == kIOReturnSuccess);};
    gScript = {[&] {CHECK(gPlayed.size() == 6); click(1);}, [&] {passed(80000); click(2);}, [&] {passed(80000); CHECK(tell("BaldurHapticStrength", 3) == 0); click(2);},
               [&] {CHECK(tell("BaldurHapticStrength", 4) == kIOReturnBadArgument); CHECK(tell("BaldurHapticStrength", 0) == 0); CHECK(!baldur_haptics_click(1)); CHECK(tell("BaldurClick", 1) == 0);},
               [&] {CHECK(tell("BaldurHapticStrength", 1) == 0); CHECK(baldur_haptics_click(1)); CHECK(!baldur_haptics_click(0) && !baldur_haptics_click(3)); CHECK(tell("Else", 1) == kIOReturnUnsupported);}};
    baldur_haptics_start();
    CHECK(gPlayed.size() == 6 + 8);
    const Played want[] = {{0, 0, 1, 0x50}, {0, 1, 1, 0x50}, {0, 0, 1, 0x50}, {0, 1, 1, 0x50}, {0, 0, 2, 0x60}, {0, 1, 2, 0x60},
                           {0, 0, 1, 0x38}, {0, 1, 1, 0x38}, {0, 0, 2, 0x60}, {0, 1, 2, 0x60}, {0, 0, 2, 0x80}, {0, 1, 2, 0x80}, {0, 0, 1, 0x28}, {0, 1, 1, 0x28}};
    for (size_t i = 0; i < gPlayed.size(); ++i) CHECK(gPlayed[i].motor == want[i].motor && gPlayed[i].wave == want[i].wave && gPlayed[i].gain == want[i].gain);
    printf("from the wish to the second motor: %llu us, %llu us with a new strength\n", gPlayed[7].at - asked[0], gPlayed[9].at - asked[1]);
    CHECK(gPlayed[9].at - asked[1] < 1500);
    CHECK(gModel[0].resetLow && gModel[1].resetLow && !baldur_haptics_click(1));       // restart: held in reset, nothing more

    fresh();                                                    // a transfer fails anywhere in the setting up: never a motor on, always the other one
    gScript = {[] {}};
    baldur_haptics_start();
    const int all = gTransfers / 2;
    for (int i = 0; i < all; ++i) {
        fresh();
        gFailAt = i;
        gScript = {[] {CHECK(baldur_haptics_click(1));}};
        baldur_haptics_start();
        CHECK(gPlayed.size() == (said("held in reset") ? 1 : 2) || said("a fault"));
        CHECK(said("left motor (0x5b): AW86937 revision 0x1 ready"));
    }
    printf("setting up a chip: %d transfers, each one failed once\n", all);
    for (int i = 0; i < 40; ++i) {                              // and anywhere around a click
        fresh();
        gScript = {[&] {gFailAt = gTransfers + i; CHECK(baldur_haptics_click(2));}, [] {passed(500000); CHECK(baldur_haptics_click(2));}};
        baldur_haptics_start();
        CHECK(gPlayed.size() >= 3 && gPlayed.size() <= 4 && gModel[0].resetLow && gModel[1].resetLow);
    }

    fresh();                                                    // a chip that lost its supply for a moment gets everything again
    gScript = {[] {gModel[1].forget(); CHECK(baldur_haptics_click(1));}, [] {CHECK(baldur_haptics_click(1));}};
    baldur_haptics_start();
    CHECK(said("left motor: has forgotten its setting (-84") && gPlayed.size() == 3);

    fresh();                                                    // one that never stops: 100 ms (checked in passed), then reset; after a few times off
    gScript.assign(8, [] {gModel[0].stuck = true; CHECK(baldur_haptics_click(1)); });
    baldur_haptics_start();
    CHECK(said("right motor: went on playing") && said("right motor: off until the next start") && !said("no motor left"));

    fresh();                                                    // a fault after the wave
    gScript = {[] {CHECK(baldur_haptics_click(1)); gModel[0].reg[kEvents] = 0x04;}, [] {CHECK(baldur_haptics_click(1));}};
    baldur_haptics_start();
    CHECK(said("right motor: reports a fault (-5, events 0x4)") && gPlayed.size() == 4);

    fresh();                                                    // both gone: the driver ends
    gScript.assign(9, [] {gModel[0].deaf = gModel[1].deaf = true; baldur_haptics_click(1);});
    baldur_haptics_start();
    CHECK(said("no motor left: off") && gPlayed.empty() && !baldur_haptics_click(1));

    fresh();                                                    // too late, then too many: never more heat than the rated voltage gives
    CHECK(tell("BaldurHapticStrength", 3) == 0);
    gScript = {[] {CHECK(baldur_haptics_click(1)); passed(30000);}};
    gScript.insert(gScript.end(), 600, [] {CHECK(baldur_haptics_click(2));});
    baldur_haptics_start();
    const double seconds = double(gPlayed.back().at - gPlayed.front().at) / 1e6;
    printf("%zu strong clicks of 600 played in %.1f s, %u refused, %u too late\n", gPlayed.size() / 2, seconds, gCount.refused, gCount.stale);
    CHECK(gCount.stale == 1 && gCount.refused > 0 && double(gPlayed.size() / 2) * heat(2, 0x80) / 1e6 < seconds + 3.1 && said("some are left out"));

    fresh();                                                    // fast typing at the usual strength is never held back: 14 keys a second for a minute
    gScript.assign(840, [] {passed(46000); CHECK(baldur_haptics_click(1));});
    baldur_haptics_start();
    CHECK(gPlayed.size() == 1680 && !gCount.refused && !gCount.stale && said("200 clicks: "));
    printf("%s", gLog.substr(gLog.find("200 clicks") - 16, 130).c_str());
    puts("haptics: all tests passed");
}

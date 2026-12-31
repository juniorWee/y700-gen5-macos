// SPDX-License-Identifier: BSD-2-Clause-Patent
// The whole driver, down to the registers of the two pins and of the PMIC arbiter, against a model: an I2C slave bit by bit with an AW22127 behind it,
// and the PMIC pin that holds it in reset. The model stops the test when a register or value outside the list arrives, when more than 10 mA are set,
// when another PMIC register or value is written, when the pin would drive a level that is not meant, or when a pin is not given back.
// Nearly every test runs twice: with the chip awake at the start (the PMIC is then never written), and in reset as log 204 found it, where the pin
// has to be as found whenever the ring is dark. SHOW=1 prints the driver's log.
#include "../BaldurRing.cpp"
#include <functional>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

#define CHECK(x) ((x) ? (void)0 : (printf("%s:%d: %s\n%s", __FILE__, __LINE__, #x, gLog.c_str()), fflush(stdout), _exit(1)))

uint64_t gNowUs = 5'000'000;
kmod_info_t g_kernel_kmod_info = {"k"};
extern "C" void baldur_ring_meta_init(void) {}
std::string gLog;
typedef std::vector<uint8_t> Bytes;

bool gCold;                                                     // the chip is in reset at the start

struct Model {
    static constexpr uint32_t kFound[2] = {0x2087, 0x2087};     // function 1, pull-up, strong pull-up: the engine's
    static constexpr unsigned kChannels = 64, kOurs = 21;
    // the chip
    uint8_t reg[256] = {};
    bool deaf = false, stubborn = false, forgetsCurrent = false, losesCurrent = false, leaks = false;       // losesCurrent: with a command; leaks: awake without its pin; stubborn: does not switch off
    Bytes mail, running;
    bool ready = false;                                         // Task 1 and Processor 1 went before
    std::vector<Bytes> commands;
    unsigned darks = 0, writes = 0, resets = 0;
    uint64_t awakeAt = 0;                                       // it answers from then on
    // the bus
    int transfer = -1, failAt = -1, failFrom = -1, hookAt = -1;
    std::function<void()> hook;
    uint32_t page[2][2] = {{kFound[0], 0}, {kFound[1], 0}};     // data, clock: configuration, output
    int held = -1;                                              // a line somebody holds down: 0 data, 1 clock
    bool lastSda = true, lastScl = true, sdaOut = true, active = false, begun = false, acking = false, readBack = false, moreWanted = false;
    unsigned bit = 0, byteNo = 0;
    uint8_t shift = 0, at = 0;
    bool side = false, sideKept = false;                        // the lock; sideKept: the display's driver never lets go
    unsigned longest = 0;                                       // us that the lock was held
    uint64_t sideAt = 0;
    // the PMIC
    uint8_t pin[256] = {};
    uint32_t owner = 0;
    bool noChannel = false;
    enum How {Refused, RefusedButDone, Dropped, Garbled};
    int pinFailAt = -1, pinFailFrom = -1, pinReadFailAt = -1, pinHookAt = -1;   // which write, which read
    How how = Refused;
    std::function<void()> pinHook;
    uint8_t pinFound[256] = {};
    int pinReads = 0;
    bool pinTorn = false;                                       // the test breaks it for good
    std::vector<std::pair<uint8_t, uint8_t>> pinWrites;
    std::map<uint64_t, uint32_t> io;

    Model()
    {
        reg[Id] = 0x27, reg[Current] = 0x00;
        pin[PinType] = 0x10, pin[PinSubtype] = 0x12, pin[PinEnable] = 0x80;
        pin[PinMode] = 1, pin[PinSupply] = 1, pin[PinPull] = 5, pin[PinOut] = 0x80, pin[PinStrength] = 2;
    }
    void cold() {pin[PinMode] = 0, pin[PinSupply] = 0, pin[PinPull] = 4, pin[PinOut] = 0, pin[PinStrength] = 1;}    // log 204; supply, pull and strength made up
    bool drives() const {return (pin[PinEnable] & 0x80) && (pin[PinMode] == 1 || pin[PinMode] == 2);}
    bool inReset() const {return !(drives() && (pin[PinOut] & 0x80));}          // the board holds it low when nobody drives it
    bool asFound() const
    {
        for (uint8_t r : {PinMode, PinSupply, PinPull, PinOut, PinStrength, PinEnable}) if (pin[r] != pinFound[r]) return false;
        return true;
    }
    void setPin(uint8_t r, uint8_t v)
    {
        const bool was = inReset();
        pin[r] = v;
        if (inReset() && !was) ++resets, memset(reg + 1, 0, 0xfe), running.clear(), mail.clear(), ready = false;
        if (!inReset() && was) awakeAt = gNowUs + 5000;
    }
    void store(uint8_t r, uint8_t v)
    {
        CHECK(allowed(r, v));
        ++writes;
        if (r == Enable) {
            if (stubborn && !v) return;
            if (!v && (reg[Enable] & 1)) ++darks, running.clear();
            reg[Enable] = v;
        } else if (r == Current) {
            CHECK(reg[Enable] == 1);                            // it takes no write while it is off
            CHECK(v == 0x0b);
            if (!forgetsCurrent) reg[r] = v;
        } else if (r == Task) {
            if (v == 1) ready = false, mail.clear(), running.clear();
            if (v == 0x80) {
                CHECK(reg[Current] == 0x0b && reg[Enable] == 1 && reg[InterruptOn] == 1 && ready && !mail.empty() && reg[Processor] == 7);
                running = mail;
                commands.push_back(mail);
                if (losesCurrent) reg[Current] = 0;
            }
            reg[r] = v;
        } else if (r == Processor) {
            if (v == 1 && reg[Task] == 1) ready = true;
            reg[r] = v;
        } else if (r == Mailbox) {
            CHECK(reg[Processor] == (mail.empty() ? 3 : 7));
            mail.push_back(v);
            reg[Processor] = 3;                                 // the program took it: every byte must be announced anew
        } else if (r == SoftReset) {
            CHECK(!(reg[Enable] & 1));
            memset(reg + 1, 0, 0xfe);
        } else reg[r] = v;
    }

    // --- the wires, as in package/BaldurDp/tests/dp_model.cpp
    bool taken() const {return !(page[0][0] & 0x3c) && !(page[1][0] & 0x3c);}
    bool master(unsigned i) const {return !(page[i][0] & 1u << 9);}
    bool level(unsigned i) const {return held != int(i) && master(i) && (i == 1 || sdaOut);}
    bool answers()
    {
        if (transfer == hookAt && hook) hook();
        return (leaks || !inReset()) && gNowUs >= awakeAt && !deaf && transfer != failAt && (failFrom < 0 || transfer < failFrom);
    }
    void advance()
    {
        if (!acking && bit < 8) {
            if (readBack) sdaOut = reg[at] >> (7 - bit) & 1;
            return;
        }
        if (!acking) {
            acking = true;
            if (readBack) {sdaOut = true; return;}
            if (byteNo == 0) {
                if (!(shift & 1)) ++transfer;
                active = shift >> 1 == kAddress && answers();
            } else if (byteNo == 1) at = shift;
            else store(at, shift);
            sdaOut = !active;
            return;
        }
        acking = false, bit = 0, sdaOut = true;
        if (readBack) {if (!moreWanted) active = false;}
        else if (byteNo == 0 && (shift & 1)) readBack = true;
        ++byteNo;
        if (active && readBack) sdaOut = reg[at] >> 7;
    }
    void wires()
    {
        const bool scl = level(1), sda = master(0);
        if (scl && lastScl && sda != lastSda) {
            active = begun = !sda;
            bit = byteNo = 0, shift = 0, acking = readBack = false, sdaOut = true;
        } else if (active && scl && !lastScl) {
            if (acking) {if (readBack) moreWanted = !sda;}
            else {
                if (!readBack) shift = uint8_t(shift << 1 | sda);
                ++bit;
            }
        } else if (active && !scl && lastScl) {
            if (begun) begun = false;
            else advance();
        }
        lastSda = sda, lastScl = scl;
    }

    uint32_t get(uint64_t a)
    {
        if (a == 0x0c400000) return 0x80000001;
        if (a == 0x0c400004) return kChannels;
        if (a >= 0x0c403000 && a < 0x0c40b000) {
            const unsigned n = unsigned(a - 0x0c403000) / 4;
            return n == kOurs && !noChannel ? 0x81000000 | 0x392 : 0x81000000 | (0x100 + n);
        }
        if (a >= 0x0c42a000 && a < 0x0c432000) return owner;
        for (unsigned i = 0; i < 2; ++i) {
            if (a == 0x0f134000 + i * 0x1000) return page[i][0];
            if (a == 0x0f134004 + i * 0x1000) return (page[i][1] & 2) | level(i);
        }
        CHECK(io.count(a));
        return io[a];
    }
    void put(uint64_t a, uint32_t v)
    {
        if (a >= 0x0f134000 && a < 0x0f136000) {
            const unsigned i = unsigned(a - 0x0f134000) / 0x1000, r = a & 0xfff;
            CHECK(side && (r == 0 || r == 4));                  // only under the lock
            page[i][r / 4] = v;
            CHECK(r == 0 || !(v & 1));
            if (r == 0 && (v & 1u << 9)) CHECK(!(page[i][1] & 2));      // driven: low only, never high
            if (taken()) wires();
            return;
        }
        CHECK(!gUntil || gNowUs / 1000 <= gUntil + 3);          // nothing begins after the deadline
        const bool own = a >= 0x0c900000 && a < 0x0cd00000;
        CHECK(own || (a >= 0x0c4c0000 && a < 0x0c8c0000));      // never the arbiter's tables
        const uint64_t base = own ? 0x0c900000 + 0x200 * kOurs : 0x0c4c0000 + 0x20 * kOurs;
        CHECK(a >= base && a < base + (own ? 0x200 : 0x20));
        CHECK(!own || gLevel >= 2);
        io[a] = v;
        if (a != base) return;
        const uint8_t r = uint8_t(v >> 4);
        io[base + 8] = 1;
        if (v >> 27 == 1) {
            if (pinReads++ == pinReadFailAt) io[base + 8] = 3;
            io[base + 0x18] = pin[r];
            return;
        }
        CHECK(own && v >> 27 == 0);
        const uint8_t value = uint8_t(io[base + 0x10]);
        const int n = int(pinWrites.size());
        CHECK(pinWanted(r) >= 0 && (value == pinWanted(r) || value == pinFound[r]));        // five registers, two values each
        if (r == PinMode && value == 1 && !drives()) CHECK(pin[PinOut] == 0x80);                         // it never drives a level that is not meant
        if (!inReset() && r != PinOut && value != pinWanted(r)) CHECK(pinFailAt >= 0 || pinFailFrom >= 0);      // the level goes first
        pinWrites.push_back({r, value});
        if (n == pinHookAt && pinHook) pinHook();
        if (n == pinFailAt || (pinFailFrom >= 0 && n >= pinFailFrom)) {
            if (how == Refused || how == RefusedButDone) io[base + 8] = 3;
            if (how == Refused || how == Dropped) return;
            if (how == Garbled) return setPin(r, value ^ 0x40);
        }
        setPin(r, value);
    }
    bool pinsBack() const {return page[0][0] == kFound[0] && page[1][0] == kFound[1] && !side;}
};
Model m;

namespace baldur_torch {
uint32_t model_get(uint64_t at) {return m.get(at);}
void model_put(uint64_t at, uint32_t value) {m.put(at, value);}
}
void IOMemoryMap::release() {delete this;}
IODeviceMemory *IODeviceMemory::withRange(uint64_t base, uint64_t) {return new IODeviceMemory{base};}
IOMemoryMap *IODeviceMemory::map(unsigned) {return new IOMemoryMap{base};}
void passed(uint64_t us) {gNowUs += us;}
void IOLog(const char *format, ...)
{
    char text[600];
    va_list args;
    va_start(args, format);
    const int n = vsnprintf(text, sizeof text, format, args);
    va_end(args);
    CHECK(n < 500);
    gLog += text;
    if (getenv("SHOW")) fputs(text, stdout);
}
extern "C" bool baldur_side_bus_take(unsigned ms)
{
    CHECK(!m.side);
    if (m.sideKept) {
        passed(ms * 1000);
        return false;
    }
    CHECK(!gUntil || gNowUs / 1000 <= gUntil - 280);            // the bus's own part of it
    m.sideAt = gNowUs;
    return m.side = true;
}
extern "C" void baldur_side_bus_give(void)
{
    CHECK(m.side);
    m.side = false;
    CHECK(m.pinsBack());
    if (gNowUs - m.sideAt > m.longest) m.longest = unsigned(gNowUs - m.sideAt);
}

uint32_t gBootLevel = 2;
bool gLit = true, gMay = true, gStalls = false;                // gStalls: the test lets the time run out in the middle of something
int gCharge = -1;
int32_t gDeci = -1000;
extern "C" bool baldur_screen_lit(void) {return gLit;}
extern "C" int baldur_platform_battery_charge(void) {return gCharge;}
extern "C" int32_t baldur_platform_battery_temp_deci(void) {return gDeci;}
bool PE_parse_boot_argn(const char *name, void *value, int bytes)
{
    CHECK(!strcmp(name, "baldur-ring") && bytes == 4);
    if (gBootLevel == ~0u) return false;
    memcpy(value, &gBootLevel, 4);
    return true;
}
IOReturn IOUserClient::clientHasPrivilege(void *, const char *) {return gMay ? kIOReturnSuccess : kIOReturnNotPrivileged;}
PowerHandler gPower;
IONotifier gNotifier;
IONotifier *registerPrioritySleepWakeInterest(PowerHandler handler, void *) {gPower = handler; return &gNotifier;}

struct End {};
struct Round {};
std::vector<std::function<void()>> gScript;
size_t gAt;
unsigned gNested, gLoops;
IOLock gTheLock;
IOLock *IOLockAlloc() {return &gTheLock;}
void IOLockLock(IOLock *l) {CHECK(!l->held); l->held = 1;}
void IOLockUnlock(IOLock *l) {CHECK(l->held); l->held = 0;}
void IOLockWakeup(IOLock *l, void *, bool) {CHECK(l->held);}
int IOLockSleep(IOLock *l, void *event, int)
{
    CHECK(l->held && event == &gWish && !m.side);
    CHECK(++gLoops < 10000);
    l->held = 0;
    if (gNested) throw Round();
    if (gAt == gScript.size()) throw End();
    gScript[gAt++]();
    l->held = 1;
    return THREAD_AWAKENED;
}
int IOLockSleepDeadline(IOLock *l, void *event, uint64_t deadline, int)
{
    CHECK(l->held);
    if (event == &gServed) {                                    // power management waits: the ring's thread does its round
        l->held = 0;
        const uint64_t from = gNowUs;
        ++gNested;
        try {serve();} catch (Round) {}
        --gNested;
        l->held = 1;
        CHECK(gStalls || gNowUs - from < kDarkMs * 1000);                 // or power management would have gone on before
        return THREAD_AWAKENED;
    }
    if (gNowUs * 1000 < deadline) gNowUs = deadline / 1000;
    return THREAD_TIMED_OUT;
}
bool gStarted;
kern_return_t kernel_thread_start(thread_continue_t f, void *p, thread_t *)
{
    gStarted = true;
    try {f(p, 0);} catch (End) {}
    return KERN_SUCCESS;
}

// --- the tests
unsigned gPassed;
void test(const char *name, std::function<void()> body)
{
    fflush(stdout);
    const pid_t child = fork();
    if (!child) {
        if (gCold) m.cold();
        memcpy(m.pinFound, m.pin, sizeof m.pin);
        body();
        CHECK(m.pinsBack());
        if (!gCold) CHECK(m.pinWrites.empty());
        if (!m.pinTorn) CHECK(gPin.raised() == !m.asFound() && (m.running.empty() ? m.asFound() : m.pin[PinOut] == 0x80));
        CHECK(m.longest < 6000);                                // the display's driver never waits longer than this for the pins
        fflush(stdout);
        _exit(0);
    }
    int status = 0;
    waitpid(child, &status, 0);
    if (status) {
        printf("FAILED: %s (%s)\n", name, gCold ? "in reset at the start" : "awake at the start");
        exit(1);
    }
    ++gPassed;
}
void start(std::vector<std::function<void()>> script = {})
{
    gScript = std::move(script);
    baldur_ring_start();
}
bool said(const char *what) {return gLog.find(what) != std::string::npos;}
IOReturn tell(std::map<std::string, OSObject *> what)
{
    OSDictionary d;
    d.all = std::move(what);
    CHECK(gService);
    return gService->setProperties(&d);
}
IOReturn mode(uint64_t n) {return tell({{"BaldurRingMode", new OSNumber(n)}});}
IOReturn one(uint32_t rgb) {return tell({{"BaldurRingMode", new OSNumber(1)}, {"BaldurRingColour", new OSNumber(rgb)}});}
void battery(int percent, bool charging, bool cable)
{
    gCharge = percent < 0 ? -1 : percent | charging << 8 | cable << 9;
    baldur_ring_battery();
}
void panel(bool lit) {gLit = lit, baldur_ring_panel();}

// The bytes, written down by hand from the format in the Linux patches (0048: the header of 30 bytes; 0154: both headers and their fields).
Bytes steady(uint8_t r, uint8_t g, uint8_t b)
{
    return {0x00, 0x80, 0x01, 0x01, 0x07, 0x00, 0x00, 0x01, 0x01, 0x00, 0x00, 0x00, 0x01, 0x09, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x01, 0xf4, 0x80, 0x80, r, g, b};
}
Bytes breath(uint8_t r, uint8_t g, uint8_t b)
{
    return {0x00, 0x80, 0x01, 0x01, 0x07, 0x00, 0x00, 0x01, 0x01, 0x00, 0x00, 0x00, 0x01, 0x09, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x07, 0xd0, 0x0c, 0x80, r, g, b, 0x01, 0x90, 0x80, 0x80, r, g, b,
            0x07, 0xd0, 0x80, 0x0c, r, g, b, 0x01, 0x90, 0x0c, 0x0c, r, g, b};
}
const Bytes kTurning = {0x00, 0x80, 0x00, 0x01, 0x04, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x40, 0x0b, 0xb8, 0x00, 0x09, 0x01, 0x09, 0x00, 0x00, 0x00,
                        0x80, 0x00, 0x00, 0x80, 0x31, 0x00, 0x61, 0x61, 0x00, 0x11, 0x80, 0x00, 0x00, 0x80, 0x41, 0x00, 0x51, 0x80, 0x00, 0x09, 0x80, 0x41, 0x00, 0x80,
                        0x80, 0x00, 0x41};
const Bytes kChanging = {0x00, 0x80, 0x00, 0x01, 0x04, 0x00, 0x00, 0x01, 0x00, 0x00, 0x0b, 0xb8, 0x06, 0x66, 0x01, 0x09, 0x01, 0x06, 0x00, 0x00, 0x00,
                         0x80, 0x00, 0x00, 0x80, 0x51, 0x00, 0x00, 0x80, 0x00, 0x00, 0x61, 0x80, 0x00, 0x00, 0x80, 0x61, 0x00, 0x80};

void once();
void everyStart();
void resetPin();

int main()
{
    once();
    for (bool cold : {false, true}) gCold = cold, everyStart();
    gCold = true;
    resetPin();
    printf("ring: %u tests passed\n", gPassed);
    return 0;
}

void once()
{
    // ---- the encoder and the limits by themselves
    test("bytes against Linux's own", [] {
        Command c;
        const Fade fade[] = {{500, 255, 255}};
        CHECK(c.fades({1, 2, 3}, fade, 1) && c.length == 37);
        Bytes linux48 = {0x00, 0x80, 0x01, 0x01, 0x07, 0x00, 0x00, 0x01, 0x01, 0x00, 0x00, 0x00, 0x01, 0x09, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
                         0x00, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x01, 0xf4, 0xff, 0xff, 1, 2, 3};
        CHECK(Bytes(c.bytes, c.bytes + c.length) == linux48);
        // "1638 cw", the vendor's rainbow as the Linux text gives it, at full level
        const uint32_t rainbow[] = {0xff0000, 0xff0a00, 0xffaa00, 0xaaaa00, 0x0120ff, 0x0000ff, 0xb400ff, 0xff00ff, 0xffcc99};
        CHECK(c.turning(1638, rainbow, 9, 255) && c.length == 48);
        const Bytes head = {0x00, 0x80, 0x00, 0x01, 0x04, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x40, 0x06, 0x66, 0x00, 0x09, 0x01, 0x09, 0x00, 0x00, 0x00};
        CHECK(Bytes(c.bytes, c.bytes + 21) == head);
        for (unsigned i = 0; i < 9; ++i) CHECK((uint32_t(c.bytes[21 + 3 * i]) << 16 | c.bytes[22 + 3 * i] << 8 | c.bytes[23 + 3 * i]) == rainbow[i]);
    });
    test("encoder refuses what does not fit", [] {
        Command c;
        const Fade five[5] = {{500, 1, 1}, {500, 1, 1}, {500, 1, 1}, {500, 1, 1}, {500, 1, 1}}, quick[] = {{99, 1, 1}};
        const uint32_t ten[10] = {};
        CHECK(!c.fades({}, five, 0) && !c.fades({}, five, 5) && !c.fades({}, quick, 1) && !c.fades({}, nullptr, 1) && !c.length);
        CHECK(c.fades({}, five, 4) && c.length == Command::kMost);
        CHECK(!c.turning(3000, ten, 10, 1) && !c.turning(3000, ten, 0, 1) && !c.turning(99, ten, 1, 1) && !c.changing(3000, nullptr, 1, 1) && !c.length);
        CHECK(!commandFor({Kind::Dark, 0}, &c));
    });
    test("current clamps", [] {
        for (unsigned ma = 0; ma < 300; ++ma) CHECK(currentFor(ma).milliamps <= 10 && (ma < 2 || currentFor(ma).milliamps <= ma));
        CHECK(currentFor(10).code == 0x0b && currentFor(30).code == 0x0b && currentFor(~0u).code == 0x0b);
        CHECK(!allowed(Current, 0x03) && !allowed(Current, 0x0c) && !allowed(Current, 0x04) && !allowed(Current, 0x05) && !allowed(Current, 0xff));
    });
    test("list of allowed writes", [] {
        unsigned n = 0;
        for (unsigned r = 0; r < 256; ++r)
            for (unsigned v = 0; v < 256; ++v) n += r != Mailbox && allowed(uint8_t(r), uint8_t(v));
        CHECK(n == 1 + 2 + 3 + 3 + 1 + 6 + 1 + 1);
        for (unsigned v = 1; v < 256; ++v) CHECK(!allowed(Page, uint8_t(v)));       // the pages behind which the flash is
    });
    test("policy: borders do not flutter", [] {
        Policy p;
        Choice c{Mode::Battery};
        World w;
        w.percent = 36;
        const Look up = p.look(c, w);
        w.percent = 35;
        CHECK(p.look(c, w) == up);
        w.percent = 34;
        CHECK(!(p.look(c, w) == up));
        w.percent = 35;
        CHECK(!(p.look(c, w) == up));
        Policy fresh;
        CHECK(fresh.look(c, w).colour == 0xff5000);
        c.mode = Mode::Heat, w.deci = 320;
        CHECK(p.look(c, w).colour == 0x00ff40);
        w.deci = 311;
        CHECK(p.look(c, w).colour == 0x00ff40);
        w.deci = 309;
        CHECK(p.look(c, w).colour == 0x00c0ff);
        for (int d = -999; d < 2000; ++d) w.deci = d, (void)p.look(c, w);
        for (int k = 0; k <= 255; ++k) w.percent = k, c.mode = Mode::Battery, (void)p.look(c, w);
    });

}

void everyStart()
{
    // ---- levels
    test("no word: nothing", [] {gBootLevel = ~0u; start(); CHECK(!gStarted && gLog.empty());});
    test("level 0: nothing", [] {gBootLevel = 0; start(); CHECK(!gStarted && gLog.empty());});
    test("level 4: nothing", [] {gBootLevel = 4; start(); CHECK(m.transfer == -1 && m.io.empty() && said("no such level"));});
    test("level 1: looks, writes nothing", [] {
        gBootLevel = 1;
        m.reg[Enable] = 1;
        start();
        CHECK(!m.writes && m.pinWrites.empty() && !gService && !gPower);
        if (gCold) CHECK(said("is LOW OR OFF: type 10.12 mode 00 supply 00 pull 04 out 00 strength 01 enable 80 status 00, ours") && said("nobody at 0x6a") &&
                         said("level 2 would raise its pin (supply 01, strength 02, out 80, mode 01, pull 05)"));
        else CHECK(said("reset pin (PMIC block 392) is high") && said("as found: chip 0x27 at 0x6a: an AW22127") && said("enable 01"));
    });
    test("off until somebody chooses", [] {
        start({[] {panel(false);}, [] {panel(true);}, [] {battery(50, true, true);}});
        CHECK(!m.writes && m.asFound() && gService && gService->shown["BaldurRingReady"] == 1 && gService->shown["BaldurRingMode"] == 0 && said("ready: service BaldurRing"));
    });

    test("another chip", [] {m.reg[Id] = 0x18; start(); CHECK(!m.writes && !gService && m.asFound() && said("NOT AN AW22127"));});

    // ---- modes
    test("every mode's bytes", [] {
        start({[] {one(0x123456);}, [] {CHECK(m.running == steady(0x12, 0x34, 0x56)); gDeci = 455; mode(3);},
               [] {CHECK(m.running == steady(0xff, 0, 0)); mode(4);}, [] {CHECK(m.running == kChanging); mode(5);},
               [] {CHECK(m.running == kTurning); battery(20, true, true); mode(2);}, [] {CHECK(m.running == breath(0xff, 0x50, 0)); battery(100, false, true);},
               [] {CHECK(m.running == steady(0, 0xff, 0)); mode(0);}});
        CHECK(m.running.empty() && !m.reg[Enable] && m.darks == 1 && m.commands.size() == 6);
        CHECK(gService->shown["BaldurRingMode"] == 0 && gService->shown["BaldurRingColour"] == 0x123456);
    });
    test("a command only when something changes", [] {
        start({[] {battery(50, true, true); mode(2);}, [] {battery(51, true, true);}, [] {battery(52, true, true);}, [] {mode(2);}, [] {panel(true);}});
        CHECK(m.commands.size() == 1);
    });
    test("static modes are not woken by the battery", [] {
        start({[] {one(0xff);}, [] {
            const uint32_t before = gWish;
            battery(5, false, false), battery(6, true, true);
            CHECK(gWish == before);
            mode(4);
        }, [] {const uint32_t before = gWish; battery(5, false, false); CHECK(gWish == before);}});
        CHECK(m.running == kChanging);
    });
    test("quick succession: only the newest", [] {
        start({[] {for (unsigned i = 1; i < 200; ++i) one(i); mode(4); mode(5);}});
        CHECK(m.commands.size() == 1 && m.running == kTurning);
    });
    test("a choice while a command is on its way: two commands, the newest stays", [] {
        m.hookAt = 60;
        m.hook = [] {one(0x0000ff), one(0x00ff00);};
        start({[] {one(0xff0000);}});
        CHECK(m.commands.size() == 2 && m.running == steady(0, 255, 0));
    });
    test("a wish without end gets five commands a second at most", [] {
        std::vector<std::function<void()>> wishes;
        for (unsigned i = 1; i <= 50; ++i) wishes.push_back([i] {one(i);});
        const uint64_t from = gNowUs;
        start(wishes);
        CHECK(m.commands.size() == 50 && gNowUs - from > 50 * 200'000);
    });
    test("black is dark; unknown readings are dark", [] {
        start({[] {one(0);}, [] {mode(2);}, [] {mode(3);}});
        CHECK(!m.writes);
    });

    // ---- panel, cable, sleep, restart
    test("dark with the panel", [] {
        start({[] {one(0xff0000);}, [] {panel(false);}, [] {CHECK(!m.reg[Enable] && m.running.empty()); panel(true);}});
        CHECK(m.running == steady(255, 0, 0) && m.darks == 1);
    });
    test("dark panel: battery mode stays only while charging", [] {
        start({[] {battery(50, true, true); mode(2);}, [] {panel(false);}, [] {CHECK(m.running == breath(0xff, 0xb0, 0)); battery(70, true, true);},
               [] {CHECK(m.running == breath(0x80, 0xff, 0)); battery(100, false, true);}, [] {CHECK(m.running.empty()); battery(99, false, false);}});
        CHECK(m.running.empty() && !m.reg[Enable]);
    });
    test("dark panel at the choice", [] {gLit = false; start({[] {mode(5);}}); CHECK(!m.writes);});
    test("only on the cable", [] {
        start({[] {CHECK(!tell({{"BaldurRingMode", new OSNumber(5)}, {"BaldurRingOnlyOnCable", new OSBoolean(true)}}));}, [] {CHECK(!m.writes); battery(50, false, true);},
               [] {CHECK(m.running == kTurning); battery(50, false, false);}});
        CHECK(m.running.empty() && m.darks == 1);
    });
    for (uint32_t message : {0x250u, 0x310u, 0x255u})
        test("dark before a restart", [message] {
            start({[] {mode(5);}, [message] {
                CHECK(!gPower(nullptr, nullptr, message, nullptr, nullptr, 0));
                CHECK(!m.reg[Enable] && m.running.empty());     // when power management goes on
                mode(4);
            }});
            CHECK(m.running.empty() && !said("NOT DARK"));
        });
    test("dark during sleep, back after it", [] {
        start({[] {battery(50, true, true); mode(2);}, [] {
            gPower(nullptr, nullptr, kIOMessageSystemWillSleep, nullptr, nullptr, 0);
            CHECK(!m.reg[Enable]);
            gPower(nullptr, nullptr, kIOMessageSystemHasPoweredOn, nullptr, nullptr, 0);
        }});
        CHECK(m.running == breath(0xff, 0xb0, 0));
    });
    test("a restart in the middle of a command", [] {
        m.hookAt = 40;
        m.hook = [] {IOLockLock(gLock); gClosing = true; gHurry = 1; wishLocked(); IOLockUnlock(gLock);};
        start({[] {mode(5);}});
        CHECK(m.commands.empty() && m.darks == 1 && !m.reg[Enable] && gOver && m.transfer < 70);
    });
    if (!gCold)
        test("on from before this start: dark first", [] {m.reg[Enable] = 1; start(); CHECK(m.darks == 1 && said("on from before") && gService);});
    test("restart after the end of this driver does not wait", [] {
        start({[] {m.failFrom = m.transfer + 20; mode(5);}});
        CHECK(gOver);
        const uint64_t from = gNowUs;
        gPower(nullptr, nullptr, kIOMessageSystemWillRestart, nullptr, nullptr, 0);
        CHECK(gNowUs == from);
    });

    // ---- bad values
    test("property values", [] {
        start({[] {
            CHECK(one(0xff0000) == kIOReturnSuccess);
            for (uint64_t bad : {6ull, 7ull, 255ull, 256ull, 0x100000001ull, ~0ull}) CHECK(mode(bad) == kIOReturnBadArgument);
            for (uint64_t bad : {0x1000000ull, 0xffffffffull, 0x1000000ffull, ~0ull}) CHECK(tell({{"BaldurRingColour", new OSNumber(bad)}}) == kIOReturnBadArgument);
            CHECK(tell({{"BaldurRingMode", new OSString}}) == kIOReturnBadArgument && tell({{"BaldurRingMode", new OSBoolean(true)}}) == kIOReturnBadArgument);
            CHECK(tell({{"BaldurRingColour", new OSString}}) == kIOReturnBadArgument && tell({{"BaldurRingOnlyOnCable", new OSNumber(1)}}) == kIOReturnBadArgument);
            CHECK(tell({}) == kIOReturnUnsupported && tell({{"BaldurClick", new OSNumber(1)}}) == kIOReturnUnsupported);
            // one bad value and none of them counts
            CHECK(tell({{"BaldurRingMode", new OSNumber(5)}, {"BaldurRingColour", new OSNumber(~0ull)}}) == kIOReturnBadArgument);
            OSString text;
            CHECK(gService->setProperties(&text) == kIOReturnBadArgument && gService->setProperties(nullptr) == kIOReturnBadArgument);
            gMay = false;
            CHECK(mode(5) == kIOReturnNotPrivileged);
        }});
        CHECK(m.commands.size() == 1 && m.running == steady(255, 0, 0));
    });

    // ---- a bus that fails
    static unsigned most;
    {
        int pipes[2];
        CHECK(!pipe(pipes));
        test("transfers of a whole round", [&] {
            start({[] {one(0xff0000);}, [] {mode(5);}, [] {mode(0);}});
            const int n = m.transfer + 1;
            CHECK(write(pipes[1], &n, sizeof n) == sizeof n);
        });
        CHECK(read(pipes[0], &most, sizeof most) == sizeof most && most > 150 && most < 400);
    }
    for (unsigned n = 0; n < most; ++n)
        test("one transfer fails", [n] {
            m.failAt = int(n);
            start({[] {one(0xff0000);}, [] {mode(5);}, [] {mode(0);}, [] {one(0xff);}, [] {mode(5);}});
            if (n || !gCold) CHECK(!m.reg[Enable] && m.running.empty());        // the chip listens again: it was made dark
            if (gCold && !n) return CHECK(!gOver && gService->shown["BaldurRingReady"]);        // nobody answers there anyway
            if (n < 7u + gCold) CHECK(!gService && said(n > gCold ? "cannot be read" : "nobody at"));
            else CHECK(said("STOPPED") && said("The ring is dark") && !gService->shown["BaldurRingReady"] && gOver);
            CHECK(m.transfer < int(n) + 30);                    // and nothing more was sent
        });
    for (unsigned n = 7 + gCold; n < most; ++n)
        test("the bus is dead from one transfer on", [n] {
            m.failFrom = int(n);
            const uint64_t from = gNowUs;
            start({[] {one(0xff0000);}, [] {mode(5);}, [] {mode(0);}});
            CHECK(said("STOPPED") && gOver && m.transfer < int(n) + 6 && gNowUs - from < 5'000'000);
            if (gCold) CHECK(m.running.empty() && said("The ring is dark, its reset pin as found"));        // without the bus
            CHECK(!(m.reg[Enable] & 1) || said("NOT KNOWN TO BE DARK"));
        });
    for (int line : {0, 1})
        test("a line held down", [line] {
            start({[line] {m.held = line; mode(5);}});
            CHECK(!m.writes && said("STOPPED") && said("never free") && gNowUs < 12'000'000);
        });
    test("the display's driver keeps the bus", [] {
        start({[] {m.sideKept = true; mode(5);}});
        CHECK(!m.writes && said("STOPPED") && gNowUs < 12'000'000);
    });
    test("the current is not taken: no command", [] {m.forgetsCurrent = true; start({[] {mode(5);}}); CHECK(m.commands.empty() && m.darks == 1 && said("did not take a setting"));});
    test("the chip does not go off", [] {
        m.stubborn = true;
        start({[] {mode(5);}, [] {mode(0);}});
        CHECK(gOver && said(gCold ? "The ring is dark, its reset pin as found" : "NOT KNOWN TO BE DARK"));
    });
    test("sleep and restart while the display's driver keeps the bus", [] {
        start({[] {mode(5);}, [] {
            m.sideKept = true;
            const uint64_t from = gNowUs;
            gPower(nullptr, nullptr, kIOMessageSystemWillSleep, nullptr, nullptr, 0);
            CHECK(gNowUs - from >= 1'000'000 && gNowUs - from < 1'300'000 && m.running.empty() == gCold && said("NOT KNOWN TO BE DARK before sleep") == !gCold && !gOver);
            m.sideKept = false;
            gPower(nullptr, nullptr, kIOMessageSystemHasPoweredOn, nullptr, nullptr, 0);
        }, [] {
            CHECK(m.running == kTurning && !gUntil);
            m.sideKept = true;
            gPower(nullptr, nullptr, kIOMessageSystemWillPowerOff, nullptr, nullptr, 0);
            const uint64_t until = gUntil;
            gPower(nullptr, nullptr, kIOMessageSystemPagingOff, nullptr, nullptr, 0);
            CHECK(gUntil == until && gOver && m.running.empty() == gCold && said("NOT KNOWN TO BE DARK before the restart") == !gCold);
        }});
    });

    // ---- the self test
    test("self test", [] {
        gBootLevel = 3;
        const uint64_t from = gNowUs;
        start({[] {mode(5);}});
        CHECK(said("self test 1/12: red: steady ff0000, 37 bytes") && said("self test 4/12: off: dark") && said("self test 12/12: off: dark") &&
              said("self test done: 12 of 12 good, 10 commands sent, the bus held for "));
        if (gCold) CHECK(m.resets == 3 && said("asked for its number the chip gives: no answer: good"));
        CHECK(gNowUs - from < 60'000'000 && m.running == kTurning && !said("NOT AS SET"));
    });
    test("self test: a restart in the middle", [] {
        gBootLevel = 3;
        m.hookAt = 400;
        m.hook = [] {gClosing = true; gHurry = 1; ++gWish;};
        start();
        CHECK(!m.reg[Enable] && gOver && m.commands.size() < 5);
    });
    test("self test: a transfer fails", [] {gBootLevel = 3; m.failAt = 300; start(); CHECK(said("FAILED: no answer") && said("STOPPED in the self test") && !gService && !m.reg[Enable]);});

    test("self test: a setting does not hold: the first time is the end", [] {
        gBootLevel = 3, m.losesCurrent = true;
        start();
        CHECK(m.commands.size() == 1 && m.running.empty() && !m.reg[Enable] && !gService && gOver && said("current 00 00") && said("NOT AS SET") && said("STOPPED in the self test"));
        CHECK(!said("self test 2/12") && !said("self test done"));
    });
}

// The pin itself, always from a chip in reset.
void sleepNow()                                                 // as powerMessage() says it, from the middle of something
{
    gClosing = true, gHurry = 1, gUntil = nowMs() + kWorkMs, ++gWish;
}

void resetPin()
{
    typedef std::vector<std::pair<uint8_t, uint8_t>> Writes;
    static const Writes kRaise = {{0x41, 1}, {0x45, 2}, {0x44, 0x80}, {0x40, 1}, {0x42, 5}}, kLower = {{0x44, 0}, {0x42, 4}, {0x40, 0}, {0x45, 1}, {0x41, 0}};
    test("raised for a look, as found when dark, in this order", [] {
        start({[] {CHECK(m.asFound()); one(0xff0000);}, [] {CHECK(m.running == steady(255, 0, 0)); mode(4);}, [] {mode(0);}, [] {CHECK(m.asFound()); mode(5);}});
        Writes all;
        for (const Writes *w : {&kRaise, &kLower, &kRaise, &kLower, &kRaise}) all.insert(all.end(), w->begin(), w->end());      // the start, two looks, off, one look
        CHECK(m.pinWrites == all && m.running == kTurning && said("reset pin raised") && said("out of reset: chip 0x27"));
    });
    for (uint8_t direction : {1, 2})
        test("found as a working low output", [direction] {
            m.pin[PinMode] = m.pinFound[PinMode] = direction;
            start({[] {one(0xff0000);}, [] {CHECK(!m.running.empty()); mode(0);}});
            CHECK(m.running.empty() && m.resets == 2);
        });
    test("says low, but the chip answers: not written", [] {m.leaks = true; start({[] {mode(5);}, [] {mode(0);}}); CHECK(m.pinWrites.empty() && gService && m.darks == 1);});
    for (int i = 0; i < 14; ++i)
        test("not a pin that may be raised: left alone", [i] {
            const std::pair<uint8_t, uint8_t> odd[] = {{PinMode, 3}, {PinMode, 4}, {PinOut, 0x80}, {PinOut, 0x01}, {PinOut, 0x10}, {PinEnable, 0}, {PinEnable, 0x7f},
                                                       {PinType, 0x18}, {PinSubtype, 0x11}, {PinSubtype, 0x10}, {PinSubtype, 0x13}, {PinStatus, 1}};
            if (i < 12) m.pin[odd[i].first] = m.pinFound[odd[i].first] = odd[i].second;
            if (i == 12) m.owner = 3;
            if (i == 13) m.noChannel = true;
            start({[] {CHECK(false);}});
            CHECK(m.pinWrites.empty() && !m.writes && !gService && gOver && said("nobody at 0x6a") && (i > 11 || said("not one that this driver may raise") || said("is high")));
            const uint64_t from = gNowUs;
            gPower(nullptr, nullptr, kIOMessageSystemWillSleep, nullptr, nullptr, 0);
            CHECK(gNowUs == from);                              // sleep does not wait for a driver that has ended
        });
    test("a low output whose level is another block's: left alone", [] {
        m.pin[PinMode] = m.pinFound[PinMode] = 1, m.pin[PinOut] = m.pinFound[PinOut] = 2;
        start();
        CHECK(m.pinWrites.empty() && !gService);
    });

    // ---- the PMIC fails. 25 writes: up and down at the start, up, down, up. The test's end checks: as found whenever dark
    for (int how : {Model::Refused, Model::RefusedButDone, Model::Dropped, Model::Garbled})
        for (int n = 0; n < 25; ++n)
            test("one PMIC write fails", [how, n] {
                m.how = Model::How(how), m.pinFailAt = n;
                start({[] {one(0xff0000);}, [] {mode(0);}, [] {mode(5);}});
                const bool up = n % 10 < 5;
                CHECK(int(m.pinWrites.size()) > n);
                if (up) CHECK(m.asFound() && m.running.empty() && gOver && m.commands.size() == (n < 20 ? 0u : 1u) && said(n < 5 ? "the pin is as found" : "its reset pin as found"));
                else CHECK(!gOver && m.running == kTurning && !said("STOPPED"));    // putting back is tried again
                if (up) CHECK(int(m.pinWrites.size()) == n + 1 + n % 10 + 1 && (n < 5 ? !gService : !gService->shown["BaldurRingReady"]));
            });
    for (int how : {Model::Refused, Model::Dropped})
        for (int n = 0; n < 25; ++n)
            test("the PMIC takes nothing from one write on", [how, n] {
                m.how = Model::How(how), m.pinFailFrom = n, m.pinTorn = true;
                const uint64_t from = gNowUs;
                start({[] {one(0xff0000);}, [] {mode(0);}, [] {mode(5);}});
                CHECK(gOver && m.running.empty() && !m.reg[Enable] && gNowUs - from < 3'000'000);       // dark all the same: the chip's switch
                CHECK(m.asFound() || said("NOT AS FOUND"));
            });
    static int reads;
    {
        int pipes[2];
        CHECK(!pipe(pipes));
        test("PMIC reads of a whole round", [&] {
            start({[] {one(0xff0000);}, [] {mode(0);}, [] {mode(5);}});
            CHECK(write(pipes[1], &m.pinReads, sizeof m.pinReads) == sizeof m.pinReads);
        });
        CHECK(read(pipes[0], &reads, sizeof reads) == sizeof reads && reads > 80 && reads < 400);
    }
    for (int n = 0; n < reads; ++n)
        test("one PMIC read fails", [n] {
            m.pinReadFailAt = n;
            start({[] {one(0xff0000);}, [] {mode(0);}, [] {mode(5);}});
            CHECK(gOver ? m.running.empty() && m.asFound() : m.running == kTurning);
        });
    test("somebody else changed the pin: hands off", [] {
        start({[] {m.pin[PinStrength] = 3, m.pinTorn = true; mode(5);}});
        CHECK(m.pinWrites.size() == 10 && m.running.empty() && gOver && said("not as it was found") && m.pin[PinStrength] == 3);
    });

    // ---- sleep and restart
    for (int n = 10; n < 15; ++n)
        test("a restart while the pin is being raised", [n] {
            m.pinHookAt = n, m.pinHook = sleepNow;
            start({[] {mode(5);}});
            CHECK(m.commands.empty() && m.asFound() && gOver && !said("NOT") && int(m.pinWrites.size()) == 10 + 2 * (n - 9));
        });
    test("no other start than after the chip's switch and the pin's way back", [] {
        start({[] {mode(5);}, [] {
            gPower(nullptr, nullptr, kIOMessageSystemWillRestart, nullptr, nullptr, 0);
            CHECK(m.asFound() && m.darks == 1 && m.running.empty());
            const size_t before = m.pinWrites.size();
            gPower(nullptr, nullptr, kIOMessageSystemPagingOff, nullptr, nullptr, 0);
            CHECK(m.pinWrites.size() == before);
        }});
    });
    for (int n = 15; n < 20; ++n)
        test("the time is over while the pin is put back: nothing more, and the rest after the sleep", [n] {
            gStalls = true, m.pinHookAt = n, m.pinHook = [] {passed(2'000'000);};
            start({[] {mode(5);}, [n] {
                gPower(nullptr, nullptr, kIOMessageSystemWillSleep, nullptr, nullptr, 0);
                CHECK(int(m.pinWrites.size()) == n + 1 && m.running.empty() && said("NOT AS FOUND before sleep") && !gOver);
                gPower(nullptr, nullptr, kIOMessageSystemHasPoweredOn, nullptr, nullptr, 0);
            }});
            CHECK(m.running == kTurning && !gOver);
        });
    test("the time is over in the middle of a command", [] {
        gStalls = true;
        start({[] {
            m.hookAt = m.transfer + 40, m.hook = [] {sleepNow(); passed(2'000'000);};
            mode(5);
        }});
        CHECK(m.commands.empty() && said("NOT KNOWN TO BE DARK before the restart") && m.pinWrites.size() == 15);
        m.pinTorn = true, m.longest = 0;                       // the two seconds were the test's
    });
    test("self test: the chip answers in spite of its pin", [] {
        gBootLevel = 3, m.hookAt = 60, m.hook = [] {m.leaks = true;};
        start();
        CHECK(said("ITS NUMBER: NOT IN RESET") && said("STOPPED in the self test") && !gService && m.running.empty() && m.asFound());
    });
}

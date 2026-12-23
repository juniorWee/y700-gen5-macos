// SPDX-License-Identifier: BSD-2-Clause-Patent
// The whole driver against a model of the PMIC arbiter and the flash LED block behind it. The model stops the test when a flash's setting would
// reach a lit output, when more than 250 mA would flow, or when anything is written that is not the torch's. SHOW=1 prints the driver's log.
#include "../BaldurTorch.cpp"
#include <functional>
#include <map>
#include <stdlib.h>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

#define CHECK(x) ((x) ? (void)0 : (printf("%s:%d: %s\n", __FILE__, __LINE__, #x), fflush(stdout), _exit(1)))

uint64_t gNowUs = 5'000'000;
sysctl_oid_list sysctl__debug_children;

struct Model {
    static constexpr unsigned kChannels = 64, kOurs = 37, kDouble = 12;
    uint8_t reg[256] = {}, found[256];
    uint32_t version = 0x80000001, owner = 0, doubleOwner = 0;
    bool twice = false;                         // a second channel for the same block, as the arbiter's table has for some
    int8_t deaf = 0;                            // 1: no transfer ends any more. 2: every one ends as "denied"
    int dropped = -1;                           // writes to this register do not arrive
    unsigned odd = 0, reads = 0, writes = 0;    // every odd-th read brings what was read before
    uint8_t shorted = 0, open = 0x06, two = 0;  // what the block finds at outputs that are on; no LED at outputs 2 and 3
    uint8_t last = 0;
    std::map<uint64_t, uint32_t> io;
    double most = 0;
    unsigned lights = 0;                        // times that light came on

    Model()
    {
        reg[Revision] = 2, reg[Type] = kType, reg[Subtype] = kSubtype;
        for (unsigned n = 0; n < 4; ++n) reg[Timer + n] = 0x80 | 0x20, reg[Target + n] = 0x4f, reg[Strobe + n] = 0x05;     // as a camera leaves it
        reg[Clamp] = 0x7f, reg[Module] = 0, reg[Threshold1] = 1, reg[Threshold2] = 2, reg[Step] = 0x60;                   // 0x60: bits nobody knows
        memcpy(found, reg, sizeof reg);
    }
    double milliamps(unsigned n) const
    {
        if (!(reg[Module] & 0x80) || !(reg[Outputs] & 1u << n)) return 0;
        const unsigned at = reg[Target + n] & 0x7f, top = reg[Clamp] & 0x7f;
        return reg[Step] & 1u << n ? ((at < top ? at : top) + 1) * 5 : (at + 1) * 12.5;
    }
    double all() const {return milliamps(0) + milliamps(1) + milliamps(2) + milliamps(3);}
    bool restored() const {return !memcmp(found, reg, sizeof reg);}
    void store(uint8_t r, uint8_t v)
    {
        ++writes;
        const int i = [r] {
            for (unsigned k = 0; k < kFieldCount; ++k)
                if (kFields[k].reg == r) return int(k);
            return -1;
        }();
        CHECK(i >= 0);
        CHECK(!((v ^ found[r]) & ~kFields[i].mask));            // bits that are not ours stay as found
        if (r == dropped) return;
        const double before = all();
        reg[r] = v;
        if (all() > 0 && before == 0) ++lights;
        if (all() > most) most = all();
        CHECK(all() <= 250);
        for (unsigned n = 0; n < 4; ++n) {
            if (milliamps(n) == 0) continue;
            CHECK(reg[Step] & 1u << n);
            CHECK(reg[Strobe + n] == 1 && !(reg[Timer + n] & 0x80));
            CHECK((reg[Clamp] & 0x7f) == 24);
        }
    }
    uint8_t load(uint8_t r)
    {
        ++reads;
        uint8_t v = reg[r];
        if (r == Status1) {
            v = 0;
            for (unsigned n = 0; n < 4; ++n)
                if (milliamps(n) > 0) v |= uint8_t(((shorted >> n & 1) | (open >> n & 1) << 1) << 2 * n);
        }
        if (r == Status2) v = two;
        if (r == Live) v = all() > 0 ? 0x10 : 0x08;
        const uint8_t before = last;
        last = v;
        return odd && reads % odd == 0 ? before : v;
    }
    uint32_t get(uint64_t at)
    {
        if (at == 0x0c400000) return version;
        if (at == 0x0c400004) return 0x2000 | kChannels;
        if (at >= 0x0c403000 && at < 0x0c40b000) {
            const unsigned n = unsigned(at - 0x0c403000) / 4;
            CHECK(n < kChannels);
            return n == kOurs || (twice && n == kDouble) ? 0x81000000 | n << 16 | kPeripheral : n ? 0x81000000 | n << 16 | (0x300 + n) : 0;
        }
        if (at >= 0x0c42a000 && at < 0x0c432000) return (at - 0x0c42a000) / 4 == kDouble ? doubleOwner : 0x100 | owner;
        CHECK(io.count(at));
        return io[at];
    }
    void put(uint64_t at, uint32_t v)
    {
        const bool own = at >= 0x0c900000 && at < 0x0cd00000;
        CHECK(own || (at >= 0x0c4c0000 && at < 0x0c8c0000));    // never the arbiter's tables
        const uint64_t block = at & ~(own ? 0x1ffull : 0x1full), channel = (block - (own ? 0x0c900000 : 0x0c4c0000)) / (own ? 0x200 : 0x20);
        CHECK(channel == kOurs || (twice && channel == kDouble));
        CHECK(!own || !owner);
        io[at] = v;
        if (at != block) {
            CHECK(own && at == block + 0x10);
            return;
        }
        CHECK((v & 7) == 0 && !(v & ~(1u << 27 | 0xff0)));      // one byte
        const uint8_t r = uint8_t(v >> 4);
        io[block + 8] = deaf == 1 ? 0 : deaf == 2 ? 1 | 4 : 1;
        io[block + 0x18] = 0;
        if (deaf) return;
        if (v >> 27 & 1) io[block + 0x18] = load(r);
        else {
            CHECK(own);
            store(r, uint8_t(io[block + 0x10]));
        }
    }
} gModel;

uint32_t baldur_torch::model_get(uint64_t at) {return gModel.get(at);}
void baldur_torch::model_put(uint64_t at, uint32_t value) {gModel.put(at, value);}

// ---------------------------------------------------------------- the kernel around it

std::map<std::string, uint32_t> gArguments;
std::string gLog;
std::vector<std::pair<uint64_t, std::function<void()>>> gScript;        // what happens when, in microseconds
PowerHandler gPower;
thread_continue_t gThread;
int gMaps;
bool gLit = true, gRoot = true, gConsole, gWoken;
struct Over {};

extern "C" bool baldur_screen_lit(void) {return gLit;}
void passed(uint64_t us) {gNowUs += us;}
void IOLog(const char *format, ...)
{
    char line[512];
    va_list list;
    va_start(list, format);
    const int n = vsnprintf(line, sizeof line, format, list);
    va_end(list);
    CHECK(n > 0 && n < int(sizeof line) && line[n - 1] == '\n');
    gLog += line;
    if (getenv("SHOW")) printf("%9.3f %s", double(gNowUs) / 1e6, line);
}
bool PE_parse_boot_argn(const char *name, void *value, int bytes)
{
    if (!gArguments.count(name)) return false;
    memcpy(value, &gArguments[name], size_t(bytes));
    return true;
}
IOLock *IOLockAlloc() {static IOLock lock; return &lock;}
void IOLockLock(IOLock *l) {CHECK(!l->held); l->held = 1;}
void IOLockUnlock(IOLock *l) {CHECK(l->held); l->held = 0;}
void IOLockWakeup(IOLock *l, void *, bool) {CHECK(l->held); gWoken = true;}
int IOLockSleepDeadline(IOLock *l, void *, uint64_t deadline, int)
{
    CHECK(l->held);
    l->held = 0;
    gWoken = false;
    while (!gWoken) {
        if (gScript.empty()) throw Over();
        const uint64_t at = gScript[0].first;
        if (deadline && at * 1000 > deadline) {
            if (deadline / 1000 > gNowUs) gNowUs = deadline / 1000;
            break;
        }
        if (at > gNowUs) gNowUs = at;
        const auto what = gScript[0].second;
        gScript.erase(gScript.begin());
        what();
    }
    l->held = 1;
    return 0;
}
int IOLockSleep(IOLock *l, void *event, int how)
{
    CHECK(!gTorch.lit() && !gTorch.owed());                    // nobody would watch it
    return IOLockSleepDeadline(l, event, 0, how);
}
kern_return_t kernel_thread_start(thread_continue_t f, void *, thread_t *) {gThread = f; return KERN_SUCCESS;}
void IOMemoryMap::release() {--gMaps; delete this;}
IODeviceMemory *IODeviceMemory::withRange(uint64_t base, uint64_t) {return new IODeviceMemory{base};}
IOMemoryMap *IODeviceMemory::map(unsigned) {++gMaps; return new IOMemoryMap{base};}
IOReturn IOUserClient::clientHasPrivilege(void *, const char *name) {return (!strcmp(name, "root") ? gRoot : gConsole) ? kIOReturnSuccess : kIOReturnNotPrivileged;}
IONotifier *registerPrioritySleepWakeInterest(PowerHandler handler, void *) {static IONotifier n; gPower = handler; return &n;}
sysctl_oid *gSwitch;
void sysctl_register_oid(sysctl_oid *oid) {CHECK(!gSwitch && oid->oid_parent == &sysctl__debug_children && !strcmp(oid->oid_name, "baldur_torch")); gSwitch = oid;}
int sysctl_io_number(sysctl_req *request, long long now, size_t bytes, void *value, int *changed)
{
    CHECK(bytes == 4);
    request->out = now;
    *changed = 0;
    if (!request->newptr) return 0;
    const int v = int(request->value);
    memcpy(value, &v, 4);
    *changed = 1;
    return 0;
}

// ---------------------------------------------------------------- what the tests say

int wish(int level)
{
    CHECK(gSwitch);
    sysctl_req r = {true, level, 0};
    return gSwitch->oid_handler(gSwitch, nullptr, 0, &r);
}
int shows()
{
    CHECK(gSwitch);
    sysctl_req r = {false, 0, -1};
    CHECK(gSwitch->oid_handler(gSwitch, nullptr, 0, &r) == 0);
    return int(r.out);
}
bool said(const char *what) {return gLog.find(what) != std::string::npos;}
unsigned times(const char *what)
{
    unsigned n = 0;
    for (size_t at = 0; (at = gLog.find(what, at)) != std::string::npos; ++at) ++n;
    return n;
}
void power(UInt32 message) {gPower(nullptr, nullptr, message, nullptr, nullptr, 0);}
constexpr uint64_t ms = 1000, s = 1'000'000;
void at(uint64_t us, std::function<void()> what) {gScript.push_back({gNowUs + us, what});}
void start(uint32_t level)
{
    gArguments["baldur-torch"] = level;
    baldur_torch_start();
    if (!gThread) return;
    try {
        gThread(nullptr, 0);
    } catch (Over) {}
}
void dark() {CHECK(gModel.all() == 0 && gModel.restored() && shows() == 0 && !gTorch.owed());}

struct Test {const char *name; void (*run)();};
const Test kTests[] = {
    {"level 0 and no argument: nothing at all", [] {
        baldur_torch_start();
        start(0);
        CHECK(!gThread && gLog.empty() && !gMaps && !gModel.reads);
    }},
    {"level 1 looks and writes nothing", [] {
        start(1);
        CHECK(!gModel.writes && gModel.reads && !gSwitch && !gPower && !gTorch.lit());
        CHECK(said("type 18.07 revision 2") && said("execution environment 0, ours") && said("strobes 05 05 05 05"));
        CHECK(!gBus.writable());
    }},
    {"level 1 with something on: only told", [] {
        gModel.reg[Outputs] = 9, gModel.reg[Module] = 0x80;
        start(1);
        CHECK(!gModel.writes && said("outputs 09"));
    }},
    {"somebody else's block is only looked at", [] {
        gModel.owner = 3;
        start(2);
        CHECK(!gModel.writes && !gSwitch && said("belongs to execution environment 3") && said("belongs to somebody else") && !gBus.writable());
    }},
    {"of two channels the one that is ours", [] {
        gModel.twice = true, gModel.doubleOwner = 5;
        at(1 * s, [] {CHECK(wish(1) == 0);});
        at(1 * s, [] {CHECK(wish(0) == 0); dark();});
        start(2);
        CHECK(gModel.lights == 1 && said("using channel 37"));
    }},
    {"another block or arbiter: nothing", [] {
        gModel.reg[Subtype] = 0x04;
        start(2);
        CHECK(!gModel.writes && !gSwitch && said("NOT THE EXPECTED"));
    }},
    {"another arbiter: nothing", [] {
        gModel.version = 0x70020000;
        start(2);
        CHECK(!gModel.writes && !gModel.reads && !gSwitch && said("not the version 8"));
    }},
    {"three levels, then everything back", [] {
        at(1 * s, [] {CHECK(wish(1) == 0 && shows() == 1 && gModel.all() == 50 && gModel.milliamps(0) == 25 && gModel.milliamps(3) == 25);});
        at(2 * s, [] {CHECK(wish(2) == 0 && gModel.all() == 120);});
        at(3 * s, [] {CHECK(wish(3) == 0 && shows() == 3 && gModel.all() == 250);});
        at(4 * s, [] {CHECK(wish(1) == 0 && gModel.all() == 50);});
        at(5 * s, [] {CHECK(wish(4) == EINVAL && wish(-1) == EINVAL && gModel.all() == 50);});
        at(6 * s, [] {CHECK(wish(0) == 0); dark(); CHECK(wish(0) == 0);});
        start(2);
        CHECK(gModel.lights == 1 && said("every register is back") && gModel.most == 250);
    }},
    {"root and the user at the screen, nobody else", [] {
        at(1 * s, [] {gRoot = false; CHECK(wish(1) == EPERM && shows() == 0 && !gModel.lights);});
        at(2 * s, [] {gConsole = true; CHECK(wish(1) == 0);});
        at(3 * s, [] {gConsole = false; CHECK(wish(0) == EPERM && shows() == 1);});
        at(4 * s, [] {gRoot = true; CHECK(wish(0) == 0);});
        start(2);
        CHECK(gModel.lights == 1);
    }},
    {"off after ten minutes, counted from the last wish", [] {
        at(1 * s, [] {CHECK(wish(3) == 0);});
        at(300 * s, [] {CHECK(wish(3) == 0);});
        at(898 * s, [] {CHECK(gModel.all() == 250);});
        at(902 * s, [] {dark(); CHECK(said("its time is over"));});
        start(2);
        CHECK(gScript.empty());
    }},
    {"off within a second of a dark panel, and not on under one", [] {
        at(1 * s, [] {CHECK(wish(2) == 0);});
        at(2 * s, [] {gLit = false;});
        at(2300 * ms, [] {dark(); CHECK(said("the panel is dark") && wish(1) == EAGAIN && gModel.lights == 1);});
        at(3 * s, [] {gLit = true; CHECK(shows() == 0 && wish(1) == 0 && wish(0) == 0);});
        start(2);
    }},
    {"sleep while on: off before the message returns, and not on before the wake", [] {
        at(1 * s, [] {CHECK(wish(3) == 0);});
        at(2 * s, [] {power(kIOMessageSystemWillSleep); dark(); CHECK(wish(1) == EAGAIN);});
        at(3 * s, [] {power(kIOMessageSystemHasPoweredOn); dark(); CHECK(wish(1) == 0);});
        at(4 * s, [] {power(kIOMessageSystemWillSleep); power(kIOMessageSystemWillNotSleep); dark(); CHECK(wish(1) == 0 && wish(0) == 0);});
        start(2);
        CHECK(gModel.lights == 3 && said("macOS goes to sleep"));
    }},
    {"restart and power off while on", [] {
        at(1 * s, [] {CHECK(wish(3) == 0);});
        at(2 * s, [] {power(kIOMessageSystemWillRestart); dark(); CHECK(wish(1) == EAGAIN); power(kIOMessageSystemPagingOff); dark();});
        start(2);
    }},
    {"too hot: off, and refused while it stays hot", [] {
        at(1 * s, [] {CHECK(wish(3) == 0);});
        at(2 * s, [] {gModel.two = 0x20;});
        at(2300 * ms, [] {dark(); CHECK(said("TOO HOT") && wish(1) == EIO && gModel.lights == 1);});
        at(3 * s, [] {gModel.two = 0; CHECK(wish(1) == 0 && wish(0) == 0);});
        start(2);
    }},
    {"supply too low: off; at a current limit: only told", [] {
        at(1 * s, [] {CHECK(wish(3) == 0); gModel.two = 0x02;});
        at(2 * s, [] {CHECK(gModel.all() == 250 && said("at a current limit")); gModel.two = 0x01;});
        at(2300 * ms, [] {dark(); CHECK(said("THE SUPPLY IS TOO LOW"));});
        start(2);
    }},
    {"short circuit: off until the next start", [] {
        at(1 * s, [] {CHECK(wish(1) == 0); gModel.shorted = 8;});
        at(1300 * ms, [] {dark(); CHECK(said("SHORT CIRCUIT")); gModel.shorted = 0; CHECK(wish(1) == EIO);});
        start(2);
        CHECK(gModel.lights == 1);
    }},
    {"short circuit at once: off before the answer", [] {
        gModel.shorted = 1;
        at(1 * s, [] {CHECK(wish(3) == EIO); dark();});
        at(2 * s, [] {gModel.shorted = 0; CHECK(wish(3) == EIO); dark();});
        start(2);
    }},
    {"an open output, even one of ours, is no reason to stop", [] {
        gModel.open = 0x0e;
        at(1 * s, [] {CHECK(wish(3) == 0);});
        at(60 * s, [] {CHECK(gModel.all() == 250 && shows() == 3 && said("open 8"));});
        at(61 * s, [] {CHECK(wish(0) == 0); dark();});
        start(2);
        CHECK(times("changed while lit") == 0);
    }},
    {"stuck status before: refused, nothing on", [] {
        at(1 * s, [] {gModel.deaf = 1; const uint64_t t = gNowUs; CHECK(wish(1) == EIO && shows() == 0 && gNowUs - t < 50 * ms); gModel.deaf = 0; dark();});
        start(2);
        CHECK(said("THE PMIC DOES NOT ANSWER") && !gModel.lights);
    }},
    {"stuck status while on: tried until it is off for certain", [] {
        at(1 * s, [] {CHECK(wish(3) == 0); gModel.deaf = 1;});
        at(10 * s, [] {CHECK(shows() == 0 && gTorch.owed() && wish(1) == EIO && wish(0) == EIO && said("THE LED MAY STILL BE ON")); gModel.deaf = 0;});
        at(12 * s, [] {dark(); CHECK(said("off for certain") && wish(1) == 0 && wish(0) == 0);});
        start(2);
    }},
    {"denied for a moment: nothing happens", [] {
        at(1 * s, [] {CHECK(wish(3) == 0);});
        at(2100 * ms, [] {gModel.deaf = 2;});
        at(2300 * ms, [] {gModel.deaf = 0;});
        at(5 * s, [] {CHECK(gModel.all() == 250 && wish(0) == 0); dark();});
        start(2);
    }},
    {"stuck at sleep: tried again after the wake", [] {
        at(1 * s, [] {CHECK(wish(3) == 0); gModel.deaf = 1; power(kIOMessageSystemWillSleep); CHECK(gTorch.owed()); gModel.deaf = 0;});
        at(3 * s, [] {dark(); power(kIOMessageSystemHasPoweredOn);});
        start(2);
    }},
    {"a register that does not take its value: no light, the rest back", [] {
        for (const Field &f : kFields) {
            const uint8_t reg = f.reg;
            if (reg == Outputs || (reg >= Timer && ((reg - Timer) & 3) % 3 && reg < Step) || (reg > Step && reg < Outputs && ((reg - Strobe) & 3) % 3)) continue;
            at(1 * s, [reg] {
                gModel.dropped = reg;
                CHECK(wish(3) == EIO && !gModel.lights);
                gModel.dropped = -1;
                dark();
            });
        }
        at(2 * s, [] {gModel.dropped = Outputs; CHECK(wish(3) == EIO && !gModel.lights); gModel.dropped = -1; dark();});
        at(3 * s, [] {CHECK(wish(3) == 0 && wish(0) == 0);});
        start(2);
        CHECK(times("DID NOT TAKE") >= 10);
    }},
    {"outputs that do not go off: the current goes down and the steps stay", [] {
        at(1 * s, [] {CHECK(wish(3) == 0); gModel.dropped = Outputs; CHECK(wish(0) == EIO && gModel.all() == 0 && gModel.reg[Step] == (0x60 | 9) && !gModel.reg[Target]);});
        at(5 * s, [] {gModel.dropped = -1;});
        at(7 * s, [] {dark();});
        start(2);
    }},
    {"somebody else changes a setting: off", [] {
        at(1 * s, [] {CHECK(wish(1) == 0); gModel.reg[Target] = 9;});
        at(1300 * ms, [] {dark(); CHECK(said("SOMEBODY ELSE") && said("register 42 says 09"));});
        start(2);
    }},
    {"somebody else's light is not touched", [] {
        at(1 * s, [] {gModel.reg[Outputs] = 2; const unsigned w = gModel.writes; CHECK(wish(1) == EBUSY && gModel.writes == w); gModel.reg[Outputs] = 0;});
        start(2);
    }},
    {"on from before the start: put out", [] {
        gModel.reg[Outputs] = 9, gModel.reg[Module] = 0x80, gModel.reg[Step] = 0x69, gModel.reg[Target] = gModel.reg[Target + 3] = 4;
        gModel.reg[Strobe] = gModel.reg[Strobe + 3] = 1, gModel.reg[Timer] = gModel.reg[Timer + 3] = 0, gModel.reg[Clamp] = 24;
        at(1 * s, [] {CHECK(gModel.all() == 0 && !gModel.reg[Outputs] && !gModel.reg[Module] && shows() == 0);});
        start(2);
        CHECK(said("outputs 9 were on from before this start: switched off"));
    }},
    {"on from before and does not go off: no switch", [] {
        gModel.reg[Outputs] = 9, gModel.dropped = Outputs;
        start(2);
        CHECK(!gSwitch && said("DO NOT GO OFF"));
    }},
    {"every 7th to 40th answer is the one before", [] {
        gModel.odd = 9;
        for (unsigned odd = 7; odd <= 40; ++odd) {
            const uint64_t from = (odd - 7) * 10 * s;
            at(from + 1 * s, [odd] {gModel.odd = odd; CHECK(wish(3) == 0 && gModel.all() == 250);});
            at(from + 9 * s, [] {CHECK(gModel.all() == 250 && wish(0) == 0); dark();});
        }
        start(2);
        CHECK(gModel.lights == 34);
    }},
    {"the test at the start: which outputs have an LED", [] {
        gArguments["baldur-torch-test"] = 1;
        at(30 * s, [] {dark();});
        start(2);
        CHECK(gModel.lights == 4 && gModel.most == 10 && times("an LED is here") == 2 && times("open, no LED here") == 2);
        CHECK(said("test: output 2: status 08 00 00, live 10: open"));
    }},
};

int main()
{
    unsigned bad = 0, n = 0;
    for (const Test &test : kTests) {
        ++n;
        fflush(stdout);
        const pid_t child = fork();
        if (!child) {
            if (getenv("SHOW")) printf("\n--- %s\n", test.name);
            test.run();
            CHECK(gScript.empty());
            CHECK(gMaps == (gModel.reads ? gBus.writable() ? 2 : 1 : 0));
            fflush(stdout);
            _exit(0);
        }
        int status = 0;
        waitpid(child, &status, 0);
        if (status) printf("FAILED: %s\n", test.name), ++bad;
        else printf("ok: %s\n", test.name);
    }
    printf(bad ? "%u of %u FAILED\n" : "torch: all passed (%u failed of %u)\n", bad, n);
    return bad != 0;
}

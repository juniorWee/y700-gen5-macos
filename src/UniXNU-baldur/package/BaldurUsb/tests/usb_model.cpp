// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of the register sequences against a small model of the hardware. It fails when the driver touches the controller or a PHY without
// power, clock or out of reset (on the tablet that stops the machine without a log), when it writes a register that is not its own, when a
// wait does not end, and when something is not put back.
//   xcrun clang++ -std=c++20 -Wall -Wextra -DBALDUR_USB_MODEL -I package/BaldurUsb package/BaldurUsb/tests/usb_model.cpp -o /tmp/usb_model
//   /tmp/usb_model
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <set>
#include <string>

#include "../BaldurUsbBoard.h"
#include "../BaldurUsbIo.h"
#include "../BaldurUsbCore.h"
#include "../BaldurUsbPorts.h"
#include "../BaldurUsbSmmu.h"

namespace {

int gFailures;
std::string gCase;
void check(bool ok, const char *what)
{
    if (ok) return;
    ++gFailures;
    printf("FAILED %s: %s\n", gCase.c_str(), what);
}

struct Hardware {
    std::map<uint64_t, uint32_t> reg;
    std::set<uint64_t> written;
    uint64_t us = 0;
    // What is broken in a test:
    bool domainDead = false, masterDead = false, resetHangs = false, pllDead = false, rootStuck = false;
    std::set<uint32_t> refusedBanks;
    uint32_t refusedFrom = 128;         // stream match entries the hypervisor does not give away
    unsigned resetReads = 0;

    uint32_t &at(uint64_t pa) {return reg[pa];}
    uint32_t get(uint64_t pa) const {const auto found = reg.find(pa); return found == reg.end() ? 0 : found->second;}

    bool domain() const {return !(get(kGccUsbPa + UsbDomain) & 1) && !domainDead;}
    bool branch(uint32_t which) const {return (get(kGccUsbPa + which) & 1) && domain() && !(which == ClkMaster && masterDead);}
    bool coreAlive() const
    {
        return domain() && !(get(kGccUsbPa + UsbReset) & 1) && branch(ClkMaster) && branch(ClkCfgNoc) && branch(ClkAggre);
    }
    bool hsPhyAlive() const {return domain() && (get(kTcsrPa + RefClkHs) & 1) && !(get(kGccHsPa) & 1);}
    bool ssDomain() const {return !(get(kGccSsPa + SsDomain) & 1);}
    bool ssPhyAlive() const
    {
        return ssDomain() && !(get(kGccSsPa + SsPhyReset) & 1) && !(get(kGccSsPa + SsCommonReset) & 1) && (get(kGccUsbPa + ClkAux) & 1) &&
            (get(kGccUsbPa + ClkComAux) & 1) && (get(kTcsrPa + RefClkSs) & 1);
    }
    bool ssPhyRuns() const
    {
        if (pllDead || !ssPhyAlive() || (get(kSsPhyPa + PcsReset) & 1) || (get(kSsPhyPa + PcsStart) & 3) != 3 || !(get(kSsPhyPa + PcsPower) & 1) ||
            get(kSsPhyPa + ComMode) != 1 || (get(kSsPhyPa + ComResets) & 0xc)) return false;
        for (const auto &row : kSsPhyInit) if (get(kSsPhyPa + row[0]) != row[1]) return false;
        return true;
    }
    bool pipeClock() const       // what the core's reset needs
    {
        return (get(kWrapPa + WrapGeneral) & 9) == 9 || ((get(kGccUsbPa + ClkPipe) & 1) && ssPhyRuns() && !(get(kGccUsbPa + PipeSource) & 3));
    }

    void resetCore()             // the block's reset values, as far as the driver looks at them; the wrapper may well keep its own
    {
        for (auto it = reg.begin(); it != reg.end();) {
            it = it->first >= kCorePa && it->first < kWrapPa ? reg.erase(it) : std::next(it);
        }
        at(kCorePa + 0) = 0x01200020;
        at(kCorePa + 4) = 0x02000140;
        at(kCorePa + 0x10) = 0x0140ffcd;
        at(kCorePa + 0x18) = 0x1000;
        at(kCorePa + 0x500) = 0x02000402;
        at(kCorePa + 0x508) = 0x00000101;
        at(kCorePa + 0x510) = 0x03100002;
        at(kCorePa + 0x518) = 0x00000102;
        at(kCorePa + GSNPSID) = 0x33313030;
        at(kCorePa + GVERNUMBER) = 0x3230302a;
        at(kCorePa + GCTL) = 0x30c12004;
        at(kCorePa + GHWPARAMS1) = 0x01c1493b;
        at(kCorePa + GHWPARAMS3) = 0x10420086;
        at(kCorePa + GUSB2PHYCFG) = 0x40102540;
        at(kCorePa + GUSB3PIPECTL) = 0x030e1002 | 1u << 17;
        at(kCorePa + GUCTL1) = 0x0104018a | 5u << 21;
    }

    void mustLive(uint64_t pa, bool writing)
    {
        const char *problem = nullptr;
        if (pa >= kCorePa && pa < kCorePa + 0x100000 && (!coreAlive() || get(kAllowedPa) != kAllowed)) problem = "the controller";
        if (pa >= kHsPhyPa && pa < kHsPhyPa + 0x1000 && !hsPhyAlive()) problem = "the USB 2 PHY";
        if (pa >= kSsPhyPa && pa < kSsPhyPa + kSsPhyBytes && !ssPhyAlive()) problem = "the USB 3 PHY";
        if (!problem) return;
        ++gFailures;
        printf("FAILED %s: %s of %s at %#llx, which has no power, no clock or is in reset\n", gCase.c_str(), writing ? "write" : "read", problem,
               static_cast<unsigned long long>(pa));
        if (gFailures > 20) exit(1);
    }

    uint32_t read(uint64_t pa)
    {
        mustLive(pa, false);
        uint32_t value = get(pa);
        if (pa == kGccUsbPa + UsbDomain) return (value & ~kRunning) | (domain() ? kRunning : 0);
        if (pa == kGccUsbPa + UsbDomainState) return domain() ? 1u << 16 : 1u << 15;
        if (pa == kGccSsPa + SsDomain) return (value & ~kRunning) | (ssDomain() ? kRunning : 0);
        if (pa == kGccSsPa + SsDomainState) return ssDomain() ? 1u << 16 : 1u << 15;
        for (uint32_t which : {ClkMaster, ClkSleep, ClkUtmi, ClkCfgNoc, ClkAggre}) {
            if (pa == kGccUsbPa + which) return (value & ~kRunning) | (branch(which) ? 0 : kRunning);
        }
        for (uint32_t which : {ClkAux, ClkComAux}) {
            if (pa == kGccUsbPa + which) return (value & ~kRunning) | ((value & 1) && ssDomain() ? 0 : kRunning);
        }
        if (pa == kGccUsbPa + ClkPipe) return (value & ~kRunning) | ((value & 1) && ssPhyRuns() ? 0 : kRunning);
        if ((pa == kGccUsbPa + RcgMaster || pa == kGccUsbPa + RcgUtmi) && !rootStuck) return at(pa) &= ~1u;
        if (pa == kSsPhyPa + PcsStatus) return ssPhyRuns() ? 0 : 1u << 6;
        if (pa == kCorePa + DCTL && (value & kCoreReset) && !resetHangs && pipeClock() && ++resetReads > 1) return at(pa) &= ~kCoreReset;
        if (pa == kCorePa + DSTS) return (value & ~kDeviceHalted) | (get(kCorePa + DCTL) & kRunStop ? 0 : kDeviceHalted);
        if (pa == kCorePa + GSTS) return ((get(kCorePa + GCTL) >> 12) & 3) == 1 ? 0x7e800001 : 0x7e800000;
        if (pa == kCorePa + 0x20 && (value & 2)) return at(pa) &= ~2u;
        if (pa == kCorePa + 0x24) return get(kCorePa + 0x20) & 1 ? 0 : 1;
        return value;
    }

    void write(uint64_t pa, uint32_t value)
    {
        mustLive(pa, true);
        written.insert(pa);
        if (pa == kCorePa + DCTL && (value & kCoreReset)) resetReads = 0;
        if (pa == kGccUsbPa + UsbReset && (value & 1)) resetCore();
        const uint64_t smmu = pa - kSmmuPa;
        if (pa >= kSmmuPa + 0x800 && smmu < 0x1000 && uint32_t(smmu & 0x3ff) / 4 >= refusedFrom) return;
        if (pa >= kSmmuPa + 0x81000 && pa < kSmmuPa + kSmmuBytes) {
            const uint32_t bank = uint32_t((smmu >> 12) - 128), offset = smmu & 0xfff;
            if (refusedBanks.count(bank)) return;
            if (offset == 0x58) value = get(pa) & ~value;
        }
        if (pa >= kSmmuPa + 0x1000 && pa < kSmmuPa + 0x2000 && refusedBanks.count(uint32_t(smmu & 0x3ff) / 4)) return;
        at(pa) = value;
    }
} *hw;

}  // namespace

uintptr_t usb_map(uint64_t pa, uint32_t) {return uintptr_t(pa);}
uint32_t ld32(uintptr_t at) {return hw->read(at);}
void st32(uintptr_t at, uint32_t value) {hw->write(at, value);}
void usb_flush(void) {}
void usb_pause(uint32_t us)
{
    hw->us += us;
    if (hw->us > 20000000) {
        printf("FAILED %s: a wait does not end\n", gCase.c_str());
        exit(1);
    }
}

namespace {

enum class Found {Off, Fastboot, Stopped};

void prepare(Hardware &h, Found how)
{
    h.at(kGccUsbPa + UsbDomain) = how == Found::Off ? 0x00f8a201 : 0x00f8a200;
    h.at(kGccSsPa + SsDomain) = how == Found::Off ? 0x00f8a201 : 0x00f8a200;
    for (uint32_t which : {ClkMaster, ClkSleep, ClkUtmi, ClkCfgNoc, ClkAggre}) h.at(kGccUsbPa + which) = how == Found::Off ? 0 : 1;
    h.at(kTcsrPa + RefClkHs) = how == Found::Off ? 0 : 1;
    h.at(kGccUsbPa + RcgMaster + 4) = how == Found::Off ? 0 : how == Found::Fastboot ? 0x105 : 0x608;
    h.at(kGccUsbPa + RcgUtmi + 4) = 0;
    h.at(kGccUsbPa + PipeSource) = 2;
    h.at(kAllowedPa) = kAllowed;
    h.at(kSwitchPinPa) = 0x241;
    h.at(kTurnPinPa + 4) = 1;
    h.resetCore();
    if (how == Found::Fastboot) {
        h.at(kCorePa + DCTL) = kRunStop;
        h.at(kCorePa + DEVTEN) = 0x1257;
        h.at(kCorePa + GCTL) = 0x30c12004;
        h.at(kWrapPa + WrapHsPhy) = 1u << 20 | 1u << 28;
    }
    // the SMMU as the tablet's log shows it: 122 entries, 81 banks of 4 KiB, 128 pages before them
    h.at(kSmmuPa) = 0x002e0406;
    h.at(kSmmuPa + 0x20) = 0xf800067a;
    h.at(kSmmuPa + 0x24) = 0x60000051;
    h.at(kSmmuPa + 0x800 + 4 * 2) = 0x80020800;
    h.at(kSmmuPa + 0xc00 + 4 * 2) = 2;
    h.at(kSmmuPa + 0x1000 + 4 * 2) = 0x1f000;
    h.at(kSmmuPa + 0x82000) = 0xe0;
    h.at(kSmmuPa + 0x800 + 4 * 121) = 0x80000060;
    h.at(kSmmuPa + 0xc00 + 4 * 121) = 0x4f;
    h.at(kSmmuPa + 0x1000 + 4 * 0x4f) = 0x10000;
}

// Only these may ever be written: the controller, its clocks and resets, its PHYs, its pin.
bool own(uint64_t pa)
{
    static const uint32_t usb[] = {UsbReset, UsbDomain, ClkMaster, ClkSleep, ClkUtmi, RcgMaster, RcgMaster + 4, RcgUtmi, RcgUtmi + 4, ClkAux,
                                   ClkComAux, ClkPipe, PipeSource, ClkCfgNoc, ClkAggre};
    static const uint32_t superSpeed[] = {SsPhyReset, SsCommonReset, SsDomain};
    for (uint32_t r : usb) if (pa == kGccUsbPa + r) return true;
    for (uint32_t r : superSpeed) if (pa == kGccSsPa + r) return true;
    if (pa == kGccHsPa || pa == kTcsrPa + RefClkSs || pa == kTcsrPa + RefClkHs || pa == kSwitchPinPa || pa == kSwitchPinPa + 4) return true;
    return (pa >= kCorePa && pa < kCorePa + kCoreBytes) || (pa >= kWrapPa && pa < kWrapPa + 0x1000) || (pa >= kHsPhyPa && pa < kHsPhyPa + 0x1000) ||
        (pa >= kSsPhyPa && pa < kSsPhyPa + kSsPhyBytes);
}

struct Clocks {
    std::map<uint64_t, uint32_t> before;
    static bool part(uint64_t pa) {return (pa >> 12) == kGccUsbPa >> 12 || (pa >> 12) == kGccSsPa >> 12 || (pa >> 12) == kTcsrPa >> 12;}
    explicit Clocks(const Hardware &h) {for (const auto &r : h.reg) if (part(r.first)) before.insert(r);}
    void same(const Hardware &h) const
    {
        for (uint32_t r : {UsbDomain, ClkMaster, ClkSleep, ClkUtmi, ClkCfgNoc, ClkAggre}) {
            const auto found = before.find(kGccUsbPa + r);
            const bool on = found != before.end() && (found->second & 1);
            check(on == bool(h.get(kGccUsbPa + r) & 1), "a clock or the power domain is not as it was found");
        }
        const auto ss = before.find(kGccSsPa + SsDomain), hs = before.find(kTcsrPa + RefClkHs);
        check((ss->second & 1) == (h.get(kGccSsPa + SsDomain) & 1), "the USB 3 PHY's domain is not as it was found");
        check((hs->second & 1) == (h.get(kTcsrPa + RefClkHs) & 1), "the USB 2 PHY's reference is not as it was found");
        check(!(h.get(kGccUsbPa + ClkAux) & 1) && !(h.get(kGccUsbPa + ClkPipe) & 1), "a USB 3 PHY clock stays on");
    }
};

void run(const char *name, Found found, bool superSpeed, const std::function<void(Hardware &)> &breakIt, bool expected, bool expectSuperSpeed)
{
    gCase = name;
    printf("%s\n", name);
    Hardware h;
    hw = &h;
    prepare(h, found);
    breakIt(h);
    const Clocks before(h);
    Controller c;
    check(c.open(), "open");
    c.look("as found");
    check(h.written.empty(), "looking wrote something");
    const bool ok = c.powerUp() && c.initialise() && c.enterHost(superSpeed);
    check(ok == expected, expected ? "the host role does not come up" : "it should have failed");
    if (ok) {
        check(((h.get(kCorePa + GCTL) >> 12) & 3) == 1, "not a host");
        check(!(h.get(kCorePa + DCTL) & kRunStop), "the device side still runs");
        check(!(h.get(kCorePa + 0x20) & 3), "the xHCI is not stopped and reset");
        check(!(h.get(kWrapPa + WrapHsPhy) & (1u << 20 | 1u << 28)), "the device role's VBUS override is still set");
        check(!(h.get(kCorePa + GUSB2PHYCFG) & (1u << 6 | 1u << 8)), "the USB 2 PHY may suspend");
        check(!(h.get(kCorePa + GUSB3PIPECTL) & (1u << 17 | 1u << 27)), "the USB 3 PHY may suspend");
        const uint32_t settings = h.get(kCorePa + GUCTL1);
        check(((settings >> 21) & 7) == 1 && (settings & 1u << 10) && (h.get(kCorePa + GUCTL3) & 1u << 16), "host settings");
        check((h.get(kGccUsbPa + RcgMaster + 4) & 0x71f) == kMaster200MHz, "the master clock is not 200 MHz");
        check(c.superSpeed() == expectSuperSpeed, "USB 3 is not as expected");
        check(((h.get(kWrapPa + WrapGeneral) & 9) == 9) == !expectSuperSpeed, "the PIPE clock comes from the wrong PHY");
        check(!expectSuperSpeed || h.get(kSsPhyPa + ComTypeC) == 3, "the plug's orientation was not passed on");
        RootPorts ports;
        check(ports.find(c.registers()) && ports.count == 2 && ports.usb3 == 2 && ports.runtime == 0x1000, "root ports");
        c.look("host");
    }
    c.shutDown();
    before.same(h);
    if (h.get(kAllowedPa) != kAllowed) check(h.written.empty(), "something was written although the controller is not allowed");
    else if (h.coreAlive()) check(!(h.get(kCorePa + DCTL) & kRunStop) && !(h.get(kCorePa + 0x20) & 1), "something still runs after the end");
    for (uint64_t pa : h.written) if (!own(pa)) {
        ++gFailures;
        printf("FAILED %s: wrote %#llx, which is not ours\n", name, static_cast<unsigned long long>(pa));
    }
    c.shutDown();       // again: nothing
}

void smmu(const char *name, const std::function<void(Hardware &)> &change, bool expected, int entry, int bank)
{
    gCase = name;
    printf("%s\n", name);
    Hardware h;
    hw = &h;
    prepare(h, Found::Fastboot);
    change(h);
    const auto before = h.reg;
    Stream s;
    const bool ok = s.on(0x8c0004000ull);
    check(ok == expected, "result");
    if (!ok) check(!(h.get(kSmmuPa + (128 + 78) * 0x1000) & 1), "a context stays on after a failure");
    if (ok) {
        const bool same = before.count(kSmmuPa + 0xc00 + 4 * entry) && before.at(kSmmuPa + 0xc00 + 4 * entry) == uint32_t(bank);
        check(!same || !h.written.count(kSmmuPa + 0xc00 + 4 * entry), "an entry was written without need");
        check((h.get(kSmmuPa + 0x800 + 4 * entry) & 0x80007fff) == 0x80000040, "entry");
        check((h.get(kSmmuPa + 0xc00 + 4 * entry) & 0x300ff) == uint32_t(bank), "route");
        const uint64_t context = kSmmuPa + (128 + uint64_t(bank)) * 0x1000;
        check((h.get(context) & 1) && h.get(context + 0x20) == 0xc0004000 && (h.get(context + 0x24) & 0xffff) == 8, "context");
        for (uint32_t b = 0; b < 81; ++b) {
            const uint64_t other = kSmmuPa + (128 + uint64_t(b)) * 0x1000;
            const bool same = h.get(other + 0x24) >> 16 == h.get(context + 0x24) >> 16;
            check(int(b) == bank || !(h.get(other) & 1) || !same, "two contexts with one ASID");
            for (uint32_t r = 0; r < 0x1000 && int(b) != bank && !h.refusedBanks.count(b); r += 4) {
                check(!h.written.count(other + r), "another context bank was written");
            }
        }
        check(h.get(kSmmuPa + 0x1800 + 4 * bank) == 1 && ((h.get(kSmmuPa + 0x1000 + 4 * bank) >> 16) & 3) == 1, "bank attributes");
        h.at(context + 0x58) = 0x402;
        h.at(context + 0x60) = 0x1000;
        uint64_t address = 0;
        uint32_t status = 0, detail = 0;
        check(s.fault(&address, &status, &detail) && address == 0x1000 && status == 0x402, "fault report");
        check(!s.fault(&address, &status, &detail), "the fault is reported once");
    }
    s.off();
    for (uint32_t i = 0; i < 122; ++i) {
        for (uint32_t at : {0x800 + 4 * i, 0xc00 + 4 * i}) {
            const auto found = before.find(kSmmuPa + at);
            check(h.get(kSmmuPa + at) == (found == before.end() ? 0 : found->second), "an entry is not as it was found");
        }
    }
    for (uint64_t pa : h.written) {
        const uint64_t at = pa - kSmmuPa;
        check(at < 0x81000 || (at >> 12) - 128 != 0x4f, "the storage controller's bank was written");
        check(at < 0x81000 || (at >> 12) - 128 != 2, "the display's bank was written");
    }
}

void connectors()
{
    gCase = "connectors";
    Connector c;
    c.begin(Side, 0);
    for (uint64_t ms = 0; ms < 100000; ms += 50) check(c.next(ms, false, false, false) == Side, "a fixed choice moved");
    c.begin(Bottom, 0);
    for (uint64_t ms = 0; ms < 100000; ms += 50) check(c.next(ms, ms > 3000, false, false) == Bottom, "a fixed choice moved");
    c.begin(Automatic, 0);
    unsigned moves = 0, last = c.now();
    uint64_t ms = 0;
    for (; ms < 20000; ms += 50) if (c.next(ms, false, false, false) != last) {last = c.now(); ++moves;}
    check(moves == 9, "both connectors in turn every 2 s");
    while (c.now() != Bottom) c.next(ms += 50, false, false, false);
    const uint64_t plugged = ms;
    for (; ms < plugged + 60000; ms += 50) check(c.next(ms, true, false, ms > plugged + 4000) == Bottom, "left a device");
    for (const uint64_t gone = ms; ms < gone + 2900; ms += 50) check(c.next(ms, false, false, false) == Bottom, "left too soon after a device went");
    while (c.now() != Side) c.next(ms += 50, false, false, false);
    check(ms < plugged + 60000 + 4000, "does not look on");
    for (const uint64_t odd = ms; ms < odd + 14900; ms += 50) check(c.next(ms, true, false, false) == Side, "gave up too soon");
    for (int i = 0; i < 10; ++i) c.next(ms += 50, true, false, false);
    check(c.now() == Bottom, "stays with a charger that looks like a device");
    for (const uint64_t left = ms; ms < left + 590000; ms += 50) check(c.next(ms, false, false, false) == Bottom, "returned to the charger too soon");
    while (c.now() != Side && ms < 10000000) c.next(ms += 50, false, false, false);
    check(c.now() == Side, "never returns");
    check(c.next(ms += 50, false, true, false) == Bottom, "a USB 3 device is at the bottom");
}

}  // namespace

int main()
{
    const auto fine = [](Hardware &) {};
    run("found without power", Found::Off, false, fine, true, false);
    run("found as fastboot left it", Found::Fastboot, false, fine, true, false);
    run("found stopped, slower clock", Found::Stopped, false, fine, true, false);
    run("USB 3, found without power", Found::Off, true, fine, true, true);
    run("USB 3, found as fastboot left it", Found::Fastboot, true, fine, true, true);
    run("USB 3 PHY does not start", Found::Off, true, [](Hardware &h) {h.pllDead = true;}, true, false);
    run("switched off by the firmware", Found::Fastboot, false, [](Hardware &h) {h.at(kAllowedPa) = 0xe;}, false, false);
    run("no power", Found::Off, false, [](Hardware &h) {h.domainDead = true;}, false, false);
    run("no master clock", Found::Off, false, [](Hardware &h) {h.masterDead = true;}, false, false);
    run("clock source stuck", Found::Off, false, [](Hardware &h) {h.rootStuck = true;}, false, false);
    run("core reset hangs", Found::Fastboot, true, [](Hardware &h) {h.resetHangs = true;}, false, false);

    const uint32_t valid = 1u << 31;
    smmu("SMMU: no entry", fine, true, 120, 78);
    smmu("SMMU: the last two banks are never used", [](Hardware &h) {
        for (uint64_t at : {0x800 + 4 * 121, 0xc00 + 4 * 121, 0x1000 + 4 * 0x4f}) h.at(kSmmuPa + at) = 0;
    }, true, 121, 78);
    smmu("SMMU: two banks refused", [](Hardware &h) {h.refusedBanks = {78};}, true, 120, 1);
    smmu("SMMU: entry passes untranslated", [=](Hardware &h) {h.at(kSmmuPa + 0x814) = valid | 0x40; h.at(kSmmuPa + 0xc14) = 1u << 16;}, true, 5, 78);
    smmu("SMMU: own bank from the boot loader", [=](Hardware &h) {h.at(kSmmuPa + 0x814) = valid | 0x40; h.at(kSmmuPa + 0xc14) = 3;}, true, 5, 3);
    smmu("SMMU: own bank still translating", [=](Hardware &h) {
        h.at(kSmmuPa + 0x814) = valid | 0x40;
        h.at(kSmmuPa + 0xc14) = 3;
        h.at(kSmmuPa + 0x83000) = 0xe1;
        h.at(kSmmuPa + 0x83024) = 79u << 16;
    }, true, 5, 78);
    smmu("SMMU: shared bank", [=](Hardware &h) {h.at(kSmmuPa + 0x814) = valid | 0x40; h.at(kSmmuPa + 0xc14) = 0x4f;}, true, 5, 78);
    smmu("SMMU: blocked", [=](Hardware &h) {h.at(kSmmuPa + 0x814) = valid | 0x40; h.at(kSmmuPa + 0xc14) = 2u << 16;}, false, 0, 0);
    smmu("SMMU: hypervisor refuses", [](Hardware &h) {h.refusedFrom = 0;}, false, 0, 0);
    smmu("SMMU: hypervisor refuses the upper entries", [](Hardware &h) {h.refusedFrom = 32;}, true, 0, 78);
    const MemoryRange owned[] = {{0x8c0000000, 0xac0000000}, {0, 0}}, second[] = {{0x8c0000000, 0xac0000000}, {0xc8000000, 0xc8001000}};
    for (uint64_t i = 0; i < kStreamTableWords; ++i) {
        const uint64_t entry = streamTableEntry(i, owned, 2);
        check((entry != 0) == (i >= 35 && i < 43), "the table maps something else than macOS's memory");
        check(!entry || ((entry & 0xffffc0000000ull) == i << 30 && (entry & 3) == 1), "the table is not one to one");
        check(!entry || entry & 1u << 11, "a global table entry could answer for other devices");
        check((streamTableEntry(i, second, 2) != 0) == (i == 3 || (i >= 35 && i < 43)), "the second area is not mapped");
    }
    // baldur-more-memory: exactly the pages given, one to one, and the first table as before for the rest
    for (int both = 0; both < 2; ++both) {
        static uint64_t words[kStreamTablePages * kStreamTableWords];
        const uint64_t at = 0x8c4560000;
        const MemoryRange runs[] = {{0x8b0000000, 0x8b8500000}, {0x880000000, 0x8af6fd000}};
        memset(words, 0, sizeof words);
        for (uint64_t i = 0; i < kStreamTableWords; ++i) words[i] = streamTableEntry(i, owned, 1);
        StreamTables tables = {words, at, kStreamTablePages, 1};
        for (int n = 0; n <= both; ++n) check(tables.add(runs[n]), "a run does not fit into the tables");
        for (uint64_t pa = 0x87ff00000; pa < 0x8c0200000; pa += 4096) {
            uint64_t entry = words[pa >> 30], span = 1ull << 30;
            for (int level = 1; level < 3 && (entry & 3) == 3; ++level) {
                span >>= 9;
                entry = words[((entry & 0xfffffffff000ull) - at) / 8 + (pa / span) % 512];
            }
            const bool mine = pa >= 0x8c0000000 || (pa >= runs[0].begin && pa < runs[0].end) || (both && pa >= runs[1].begin && pa < runs[1].end);
            check((entry != 0) == mine, "the controller reaches other memory than macOS's, or not all of that");
            check(!entry || ((entry & 0xfffffffff000ull) == pa / span * span && (entry & 0xffc) == 0xf40), "a table below is not one to one");
            check(!entry || (entry & 3) == (span == 4096 ? 3 : 1), "a wrong kind of entry");
        }
    }
    {
        uint64_t few[2 * kStreamTableWords] = {};
        StreamTables tables = {few, 0x8c4560000, 2, 1};
        check(!tables.add({0x8b0000000, 0x8b8500000}), "a run without room for its tables is taken");
        check(!tables.add({0x8b0000000, 0x8b0000800}) && !tables.add({0x8b0000000, 0x8b0000000}), "a run that is not whole pages is taken");
    }

    connectors();
    printf(gFailures ? "%d FAILED\n" : "all passed\n", gFailures);
    return gFailures ? 1 : 0;
}

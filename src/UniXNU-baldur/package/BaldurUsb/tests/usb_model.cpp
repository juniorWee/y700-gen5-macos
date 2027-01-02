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
#include <vector>

#include "../BaldurUsbBoard.h"
#include "../BaldurUsbIo.h"
#include "../BaldurUsbCore.h"
#include "../BaldurUsbPorts.h"
#include "../BaldurUsbPlugs.h"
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
    if (ok) {                                                   // a sleep with baldur-usb-rails=2, and up again
        for (int turn = 0; turn < 3; ++turn) {
            check(c.powerUp() && c.initialise() && c.enterHost(superSpeed), "the host does not come up again");
            check(((h.get(kCorePa + GCTL) >> 12) & 3) == 1 && !(h.get(kCorePa + DCTL) & kRunStop) && c.superSpeed() == expectSuperSpeed, "not the host it was");
            c.shutDown(true);
            for (uint32_t r : {ClkMaster, ClkSleep, ClkUtmi, ClkCfgNoc, ClkAggre, ClkAux, ClkPipe})
                check(!(h.get(kGccUsbPa + r) & 1), "a clock runs on in a sleep");
            check((h.get(kGccUsbPa + UsbDomain) & 1) && !(h.get(kTcsrPa + RefClkHs) & 1) && !h.coreAlive(), "it does not rest");
        }
    }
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

// The connectors and the rule for the USB 2 lines (BaldurUsbPorts.h, Connector), fed through the real report board (BaldurUsbPlugs.h) by
// models of the two sources, with a root port and macOS that take their own time.
// What is on a connector: nothing, a device that answers, a keyboard (a HID device), a storage device, a charger or a computer (nothing answers),
// a device that answers its reset and never enumerates (a charger with a pull-up on a data line), a monitor (its hub answers; with a keyboard,
// an Ethernet adapter or a billboard device on the hub, or without).
enum What {Nothing, Device, Keyboard, Storage, Charger, MuteDevice, Monitor, MonitorWithKeyboard, MonitorWithEthernet, MonitorWithBillboard};
inline bool isMonitor(What w) {return w == Monitor || w == MonitorWithKeyboard || w == MonitorWithEthernet || w == MonitorWithBillboard;}
inline bool answers(What w) {return w == Device || w == Keyboard || w == Storage || isMonitor(w);}
inline bool inUse(What w) {return w == Keyboard || w == Storage || w == MonitorWithKeyboard || w == MonitorWithEthernet;}   // something macOS drives
struct Plugs {
    Connector c;
    PlugBoard board = {};
    uint64_t ms = 0;
    What at[2] = {Nothing, Nothing};
    uint64_t since[2] = {};                     // when that was plugged or pulled
    bool dp = false, ucsi = false;              // which sources report: the DisplayPort driver (bottom only), UCSI (both)
    bool ucsiTrust[2] = {true, true};           // UCSI has shown that it reports that connector's changes: its "nothing" is a report; false: weak (unknown) until it does
    bool ucsiStuck[2] = {};                     // UCSI reports that connector's first survey and never a change (the firmware of log 164: both)
    bool ucsiReported[2] = {};
    What portWas[2] = {Nothing, Nothing};       // what the root port still shows after a plug changed, until portUntil (the firmware is quicker)
    uint64_t portUntil[2] = {}, portFrom[2] = {};
    uint64_t teardownMs = 300;                  // how long macOS still lists the devices of the connector the lines left
    uint64_t lingerUntil = 0;
    bool wasEnumerated = false;
    bool dpSeen = false;                        // the DisplayPort driver reports on the firmware's notices only: nothing before the first plug
    bool monitorStorage = false;                // the monitor's hub carries a storage device
    bool trace = false;
    bool dpSeesCharger = true;                  // whether the alternate mode notice says mux 1 for a charger
    uint64_t dpDelay = 0, dpDisplayDelay = 360, ucsiDelay = 100, ucsiAltDelay = 0;      // the sources' latencies, ms
    uint64_t resetMs[2] = {400, 400}, enumMs[2] = {1200, 1200};                           // the device's: root port enabled, macOS has it
    bool pedLost[2] = {};                       // the device there answered its reset once, then went mute (CCS stays)
    bool usb3 = false;                          // a USB 3 device at the bottom, as the SS root port sees it
    uint8_t view[2][2] = {};                    // what each source last reported: 1 known, 2 present, 4 monitor
    unsigned moves = 0, notes = 0;
    std::vector<Connector::Why> whys;
    Connector::Why lastNote = Connector::Stayed;
    uint64_t lastMove = 0;

    // The sources report what they see now, as the drivers do: on every change.
    void feed()
    {
        for (unsigned k = 0; k < 2; ++k) {
            for (unsigned src = 0; src < 2; ++src) {
                if (src == 0 && (!dp || k != Bottom || !dpSeen)) continue;
                if (src == 1 && !ucsi) continue;
                const uint64_t delay = src == 0 ? dpDelay : ucsiDelay;
                if (ms < since[k] + delay) continue;                   // the source has not seen the change yet
                if (src == 1 && ucsiStuck[k] && ucsiReported[k]) continue;
                uint8_t v = 1;
                const bool seen = at[k] != Nothing && !(src == 0 && at[k] == Charger && !dpSeesCharger);
                if (seen) v |= 2;
                if (seen && isMonitor(at[k]) && ms >= since[k] + (src == 0 ? dpDisplayDelay : ucsiAltDelay)) v |= 4;
                if (src == 1) {
                    if (ucsiReported[k] && ((v ^ view[k][src]) & 2)) ucsiTrust[k] = true;   // a change: the firmware reports this connector's
                    if (!seen && !ucsiTrust[k]) v = 0;                                     // a weak "nothing": unknown to the USB driver
                }
                if (v != view[k][src]) {
                    view[k][src] = v;
                    if (v || ucsiReported[k]) board.report(k, src, v == 0 ? -1 : (v & 2) != 0, (v & 4) != 0, ms);
                }
                if (src == 1) ucsiReported[k] = true;
            }
        }
    }
    void withdraw(unsigned src)
    {
        for (unsigned k = 0; k < 2; ++k) {
            board.report(k, src, -1, 0, ms);
            view[k][src] = 0;
        }
        (src == 0 ? dp : ucsi) = false;
    }
    // What the root port and macOS show, as the real host does: a device on the lines; the devices of the connector left behind for a moment
    // more (macOS lets them go in its own time); the USB 3 root port on its own.
    Connector::Look look()
    {
        Connector::Look l = {};
        const unsigned on = c.now();
        const bool there = ms >= lastMove + Connector::kMoved, stale = ms < portUntil[on];
        const uint64_t plugged = stale ? portFrom[on] : since[on];
        const uint64_t from = lastMove > plugged ? lastMove : plugged;
        const What w = stale ? portWas[on] : at[on];
        l.usb2 = there && w != Nothing;
        l.enabled = l.usb2 && (answers(w) || w == MuteDevice) && ms >= from + resetMs[on] && !pedLost[on];
        const bool enumerated = l.usb2 && answers(w) && ms >= from + enumMs[on];
        l.answered = enumerated || ms < lingerUntil;
        l.storage = enumerated && (w == Storage || (isMonitor(w) && monitorStorage));
        l.busy = enumerated && (inUse(w) || (isMonitor(w) && monitorStorage));
        l.usb3 = usb3;
        wasEnumerated = enumerated;
        board.merge(&l, ms, nullptr);
        return l;
    }
    void begin(unsigned mode) {feed(); c.begin(mode, ms, look());}
    void weakUcsi() {ucsiTrust[0] = ucsiTrust[1] = false;}
    void tick()
    {
        ms += 50;
        feed();
        const unsigned before = c.now();
        const Connector::Look l = look();                                   // once: the board's merge keeps count of what it has shown
        const bool enumerated = wasEnumerated;
        c.next(ms, l);
        if (c.now() != before) {
            ++moves;
            lastMove = ms;
            if (enumerated) lingerUntil = ms + teardownMs;
            whys.push_back(c.why());
            if (trace) std::printf("  | %7llu ms: lines to %s, why %d\n", static_cast<unsigned long long>(ms), connectorName(c.now()), int(c.why()));
        } else if (c.why() != Connector::Stayed) {
            ++notes;
            lastNote = c.why();
        }
    }
    // portLag: how long the root port goes on showing what was there (the firmware's report is quicker than the port).
    void plug(unsigned k, What w, uint64_t portLag = 0)
    {
        portWas[k] = at[k];
        portFrom[k] = since[k];
        portUntil[k] = ms + portLag;
        at[k] = w;
        since[k] = ms;
        pedLost[k] = false;
        if (k == Bottom) dpSeen = true;
    }
    void run(uint64_t duration) {for (const uint64_t until = ms + duration; ms < until;) tick();}
    bool movedWithin(uint64_t duration)                                     // true when the lines moved before the time was over
    {
        const unsigned m = moves;
        for (const uint64_t until = ms + duration; ms < until && moves == m;) tick();
        return moves != m;
    }
    bool stays(unsigned where, uint64_t duration)
    {
        for (const uint64_t until = ms + duration; ms < until;) {
            tick();
            if (c.now() != where) return false;
        }
        return true;
    }
    Connector::Why lastWhy() const {return whys.empty() ? Connector::Stayed : whys.back();}
};

void connectorsLooking()        // without any report: the first versions' rule, unchanged
{
    gCase = "connectors looking";
    Connector c;
    Connector::Look none = {};
    c.begin(Side, 0, none);
    for (uint64_t ms = 0; ms < 100000; ms += 50) check(c.next(ms, none) == Side, "a fixed choice moved");
    c.begin(Bottom, 0, none);
    for (uint64_t ms = 0; ms < 100000; ms += 50) {
        Connector::Look l = {};
        l.usb2 = ms > 3000;
        check(c.next(ms, l) == Bottom, "a fixed choice moved");
    }
    c.begin(Automatic, 0, none);
    unsigned moves = 0, last = c.now();
    uint64_t ms = 0;
    for (; ms < 20000; ms += 50) if (c.next(ms, none) != last) {last = c.now(); ++moves;}
    check(moves == 9, "both connectors in turn every 2 s");
    const auto until = [&](unsigned where, uint64_t most, const Connector::Look &l) {
        const uint64_t from = ms;
        while (c.now() != where && ms - from < most) c.next(ms += 50, l);
        return c.now() == where;
    };
    check(until(Bottom, 3000, none), "never comes to the bottom");
    const uint64_t plugged = ms;
    for (; ms < plugged + 60000; ms += 50) {
        Connector::Look l = {};
        l.usb2 = true;
        l.enabled = ms > plugged + 500;
        l.answered = ms > plugged + 4000;
        check(c.next(ms, l) == Bottom, "left a device");
    }
    for (const uint64_t gone = ms; ms < gone + 2900; ms += 50) check(c.next(ms, none) == Bottom, "left too soon after a device went");
    check(until(Side, 4000, none), "does not look on");
    Connector::Look odd = {};
    odd.usb2 = true;                                            // a data line held up, nothing enabled, no device
    for (const uint64_t from = ms; ms < from + 14900; ms += 50) check(c.next(ms, odd) == Side, "gave up too soon");
    for (int i = 0; i < 10; ++i) c.next(ms += 50, odd);
    check(c.now() == Bottom, "stays with a charger that looks like a device");
    for (const uint64_t left = ms; ms < left + 590000; ms += 50) check(c.next(ms, none) == Bottom, "returned to the charger too soon");
    check(until(Side, 20000, none), "never returns");
    Connector::Look three = {};
    three.usb3 = true;
    check(c.next(ms += 50, three) == Bottom, "a USB 3 device is at the bottom");
    // A device that answered its reset and then went mute (CCS stays, PED gone): the old patience, then looking on.
    c.begin(Automatic, ms, none);
    Connector::Look ped = {};
    ped.usb2 = ped.enabled = true;
    for (const uint64_t from = ms; ms < from + 2000; ms += 50) c.next(ms, ped);
    check(c.now() == Side, "left a device that answered its reset");
    for (const uint64_t from = ms; ms < from + 10000; ms += 50) check(c.next(ms, odd) == Side, "gave up on a mute device too soon");
    check(until(Bottom, 40000, odd), "a mute device holds the lines for ever");
}

void connectorsPlugs()
{
    using W = Connector::Why;
    {   // A: the monitor first at the bottom, then the hub at the side: the hub wins (the owner's failing case, log 153).
        gCase = "plugs A: monitor, then hub";
        Plugs p;
        p.dp = p.ucsi = true;
        p.begin(Automatic);
        check(p.c.now() == Side, "starts at the side");
        p.plug(Bottom, Monitor);
        check(p.movedWithin(2000) && p.c.now() == Bottom && p.lastWhy() == W::MonitorThere, "the monitor's hub gets the lines while nothing else is there");
        check(p.stays(Bottom, 30000), "stays with the monitor's hub");
        p.plug(Side, Device);
        check(p.movedWithin(1200) && p.c.now() == Side && p.lastWhy() == W::PlugThere, "a plug at the side takes the lines from a monitor");
        check(p.stays(Side, 60000), "the keyboard keeps the lines");
        p.plug(Side, Nothing);
        check(p.movedWithin(1000) && p.c.now() == Bottom && p.lastWhy() == W::PlugGone, "back to the monitor's hub when the plug goes");
    }
    {   // A without UCSI: the side connector is unknown, nothing ever says a plug came there. From the monitor's hub, which carries nothing that
        // matters, the side gets a look now and then: the hub is found by one of them (log 164: the owner's case, UCSI never reported the side).
        gCase = "plugs A: monitor, then hub, no UCSI";
        Plugs p;
        p.dp = true;
        p.begin(Automatic);
        p.plug(Bottom, Monitor);
        check(p.movedWithin(2000) && p.c.now() == Bottom, "the monitor's hub gets the lines");
        p.run(30000);
        p.plug(Side, Device);
        const uint64_t plugged = p.ms;
        while (p.ms - plugged < Connector::kVisitMax + 2000 && !(p.c.now() == Side && p.lastWhy() == W::Peek && p.ms > p.lastMove + 2000)) p.tick();
        check(p.c.now() == Side && p.lastWhy() == W::Peek, "the hub at the side is never found");
        check(p.stays(Side, 60000), "left the hub");
        p.plug(Side, Nothing);
        check(p.movedWithin(5000) && p.c.now() == Bottom && p.lastWhy() == W::MonitorThere, "back to the monitor's hub when the hub went");
    }
    {   // The looks from a monitor's hub: 3 s after the lines arrive, then 2, 4, 8, 10, 10 s apart, 0.8 s each, when nothing is at the side.
        gCase = "plugs: looks from a monitor's hub";
        Plugs p;
        p.dp = true;
        p.begin(Automatic);
        p.plug(Bottom, Monitor);
        check(p.movedWithin(2000) && p.c.now() == Bottom, "the monitor's hub gets the lines");
        const uint64_t arrived = p.ms;
        std::vector<uint64_t> looks;
        for (const uint64_t until = p.ms + 60000; p.ms < until;) {
            p.tick();
            if (p.lastMove == p.ms && p.lastWhy() == W::Peek) looks.push_back(p.ms - arrived);
            if (p.lastMove == p.ms && p.lastWhy() == W::NothingThere) check(p.ms - looks.back() - arrived <= Connector::kPeek + 100, "a look at nothing lasted too long");
        }
        check(looks.size() == 7, "the number of looks in 60 s");
        check(looks.size() >= 2 && looks[0] >= Connector::kAnswer && looks[0] <= Connector::kAnswer + 100, "the first look is 3 s after the lines arrive");
        check(looks.size() >= 7 && looks[6] - looks[5] >= Connector::kVisitMax && looks[6] - looks[5] <= Connector::kVisitMax + 1000, "the looks settle at 10 s apart");
        // The side becomes known empty (UCSI, trusted): no more looks.
        p.ucsi = true;
        p.since[Side] = p.ms;
        const unsigned moves = p.moves;
        p.run(30000);
        check(p.moves == moves && p.c.now() == Bottom, "looked at a connector reported empty");
    }
    {   // A keyboard on the monitor's hub, or a storage device: no looks; the hub at the side is not found without UCSI, the keyboard keeps working.
        gCase = "plugs: no looks from a hub with a keyboard";
        for (int what = 0; what < 2; ++what) {
            Plugs p;
            p.dp = true;
            p.monitorStorage = what != 0;
            p.begin(Automatic);
            p.plug(Bottom, what ? Monitor : MonitorWithKeyboard);
            check(p.movedWithin(2000) && p.c.now() == Bottom, "the monitor's hub gets the lines");
            p.plug(Side, Device);
            check(p.stays(Bottom, 60000), "left a keyboard or a storage device for a look elsewhere");
        }
    }
    {   // A look finds a charger (connected, mute): 3 s, back, and the side is left alone for a long while.
        gCase = "plugs: a look finds a charger";
        Plugs p;
        p.dp = true;
        p.begin(Automatic);
        p.plug(Bottom, Monitor);
        check(p.movedWithin(2000) && p.c.now() == Bottom, "the monitor's hub gets the lines");
        p.plug(Side, Charger);
        check(p.movedWithin(4000) && p.c.now() == Side && p.lastWhy() == W::Peek, "the look");
        const uint64_t looked = p.ms;
        check(p.movedWithin(4000) && p.c.now() == Bottom && p.lastWhy() == W::NothingThere, "back from the charger");
        check(p.ms - looked >= Connector::kAnswer && p.ms - looked <= Connector::kAnswer + 100, "the look at a charger is 3 s");
        check(p.stays(Bottom, 120000), "looked at the charger again");
    }
    {   // UCSI as in log 164: it says "nothing" for both once and never reports a change. Its "nothing" is weak: the connectors stay unknown, the
        // lines look around as before; the monitor's hub is left for a look at the side now and then; the owner's hub there is found.
        gCase = "plugs: UCSI that never reports a change";
        Plugs p;
        p.dp = p.ucsi = true;
        p.weakUcsi();
        p.ucsiStuck[0] = p.ucsiStuck[1] = true;
        p.begin(Automatic);
        check(p.movedWithin(3000) && p.lastWhy() == W::Looking, "a weak nothing stopped the looking around");
        p.plug(Bottom, Monitor);                                    // the lines may be there already, looking around
        p.run(2500);
        check(p.c.now() == Bottom, "the monitor's hub does not get the lines");
        p.run(20000);
        p.plug(Side, Device);
        const uint64_t plugged = p.ms;
        while (p.ms - plugged < Connector::kVisitMax + 2000 && !(p.c.now() == Side && p.lastWhy() == W::Peek && p.ms > p.lastMove + 2000)) p.tick();
        check(p.c.now() == Side && p.lastWhy() == W::Peek, "the hub at the side is never found");
        check(p.stays(Side, 30000), "left the hub");
        p.plug(Bottom, Nothing);                                    // the monitor goes: nothing moves
        check(p.stays(Side, 10000), "moved when the monitor went");
        p.plug(Side, Nothing);                                      // the hub goes: looking around resumes, the bottom is reported empty: stays
        check(p.stays(Side, 10000), "looked at a connector the DisplayPort driver reports empty");
    }
    {   // UCSI proves itself one connector at a time: a change at the side makes the side's "nothing" count, the bottom's stays weak (its
        // reporting may be broken on its own) and is looked at until the bottom shows a change too.
        gCase = "plugs: UCSI proves itself";
        Plugs p;
        p.ucsi = true;
        p.weakUcsi();
        p.begin(Automatic);
        check(p.movedWithin(3000) && p.lastWhy() == W::Looking, "a weak nothing stopped the looking around");
        p.plug(Side, Device);
        check(p.movedWithin(3000) && p.c.now() == Side, "the plug at the side is not found");
        p.run(5000);
        p.plug(Side, Nothing);
        check(p.movedWithin(5000) && p.c.now() == Bottom && p.lastWhy() == W::PlugGone, "the bottom, still weak, is not looked at");
        p.plug(Bottom, Device);
        check(p.stays(Bottom, 20000), "left the plug at the bottom");
        p.plug(Bottom, Nothing);                                    // the bottom proves itself too: both "nothing" count, no more looking
        check(p.stays(Bottom, 30000) && p.c.now() == Bottom, "looked around though UCSI, trusted for both now, reports both connectors empty");
        p.plug(Bottom, Device);
        check(p.stays(Bottom, 5000), "moved away from a plug at the bottom");
        check(p.c.trying() == false, "a plug on the lines is still under trial after 5 s");
    }
    {   // B: the hub first at the side, then the monitor: the lines stay (the owner's working case must not regress), with every mix of sources.
        gCase = "plugs B: hub, then monitor";
        for (int sources = 1; sources < 4; ++sources) {
            Plugs p;
            p.dp = sources & 1;
            p.ucsi = sources & 2;
            p.begin(Automatic);
            p.plug(Side, Device);
            check(p.stays(Side, 10000), "the lines stay with the keyboard at the side");
            p.plug(Bottom, Monitor);                                // "USB" first (mux 1), "DisplayPort" 360 ms later
            check(p.stays(Side, 60000), "a monitor took the lines from the keyboard");
            check(p.moves == 0, "the lines moved at all");
        }
    }
    {   // B, the slow monitor: its DisplayPort report comes later than the settling time: the lines go, and come back when it does, whether or
        // not its hub has answered by then.
        gCase = "plugs B: hub, then a slow monitor";
        for (int hubFirst = 0; hubFirst < 2; ++hubFirst) {
            Plugs p;
            p.dp = true;
            p.dpDisplayDelay = hubFirst ? 2000 : 1000;
            p.resetMs[Bottom] = hubFirst ? 300 : 2500;
            p.begin(Automatic);
            p.plug(Side, Device);
            p.run(10000);
            p.plug(Bottom, Monitor);
            const uint64_t plugged = p.ms;
            check(p.movedWithin(2000) && p.c.now() == Bottom && p.lastWhy() == W::PlugThere, "a plug that is not yet a monitor gets the lines");
            check(p.movedWithin(3000) && p.c.now() == Side && p.lastWhy() == W::Monitor, "back to the keyboard once the plug is a monitor");
            check(p.ms <= plugged + p.dpDisplayDelay + 100, hubFirst ? "waited for the trial though the plug was a monitor (hub answered)" : "waited for the trial though the plug was a monitor");
            check(p.stays(Side, 30000), "stays with the keyboard");
        }
    }
    {   // C: a charger at the bottom while a keyboard is at the side: 3 s from the move, then back, and never again while the charger stays.
        gCase = "plugs C: keyboard, then a charger";
        for (int sources = 1; sources < 4; ++sources) {
            Plugs p;
            p.dp = sources & 1;
            p.ucsi = sources & 2;
            p.begin(Automatic);
            p.plug(Side, Device);
            p.run(10000);
            p.plug(Bottom, Charger);
            const uint64_t plugged = p.ms;
            check(p.movedWithin(2000) && p.c.now() == Bottom && p.lastWhy() == W::PlugThere, "the charger gets its chance");
            const uint64_t went = p.ms;
            check(p.movedWithin(5000) && p.c.now() == Side && p.lastWhy() == W::NothingAnswered, "back to the keyboard when nothing answers");
            check(p.ms - went >= Connector::kAnswer && p.ms - went <= Connector::kAnswer + 50, "the trial is 3 s from the move");
            check(p.ms - plugged < 4100, "the keyboard was without its lines for too long");
            check(p.stays(Side, 600000), "went back to the charger while it stayed");
            p.plug(Bottom, Nothing);
            check(p.stays(Side, 10000), "moved when the charger went");
            p.plug(Bottom, Charger);                                // plugged again: another chance, once
            check(p.movedWithin(2000) && p.c.now() == Bottom, "a charger plugged again gets another chance");
            check(p.movedWithin(5000) && p.c.now() == Side, "back again");
        }
    }
    {   // The charger goes during its trial: the lines come back at once; a device plugged there afterwards gets a full trial of its own.
        gCase = "plugs: charger pulled during its trial";
        Plugs p;
        p.ucsi = true;
        p.begin(Automatic);
        p.plug(Side, Device);
        p.run(10000);
        p.plug(Bottom, Charger);
        check(p.movedWithin(2000) && p.c.now() == Bottom, "the charger gets its chance");
        p.run(2700);
        p.plug(Bottom, Nothing);
        check(p.movedWithin(300) && p.c.now() == Side && p.lastWhy() == W::PlugGone, "the lines wait for a trial whose plug is gone");
        p.plug(Bottom, Device);
        p.resetMs[Bottom] = 2500;                                   // a slow one
        check(p.movedWithin(2000) && p.c.now() == Bottom && p.lastWhy() == W::PlugThere, "the device gets the lines");
        check(p.stays(Bottom, 20000), "the device inherited the charger's trial");
    }
    {   // Two chargers at boot: each is tried once; the lines do not go back onto a silent one.
        gCase = "plugs: two chargers";
        Plugs p;
        p.ucsi = true;
        p.plug(Bottom, Charger);
        p.plug(Side, Charger);
        p.run(1000);
        p.begin(Automatic);
        check(p.movedWithin(5000) && p.c.now() == Bottom && p.lastWhy() == W::NothingAnswered, "the side charger's trial");
        const unsigned moves = p.moves;
        p.run(5000);
        check(p.moves == moves && p.c.now() == Bottom && p.lastNote == W::NothingAnswered, "went back onto the silent charger");
        check(p.stays(Bottom, 60000), "moved again");
        p.plug(Side, Nothing);
        p.run(500);
        p.plug(Side, Device);
        check(p.movedWithin(2000) && p.c.now() == Side, "a device at the side is not found");
    }
    {   // A newer plug during a trial: the trial is not waited for.
        gCase = "plugs: newer plug during a trial";
        Plugs p;
        p.ucsi = true;
        p.begin(Automatic);
        p.plug(Side, Device);
        p.run(10000);
        p.plug(Bottom, Charger);
        check(p.movedWithin(2000) && p.c.now() == Bottom, "the charger gets its chance");
        p.run(500);
        p.plug(Side, Nothing);
        p.run(300);
        p.plug(Side, Device);                                       // another device, newer than the charger
        const uint64_t plugged = p.ms;
        check(p.movedWithin(2000) && p.c.now() == Side && p.lastWhy() == W::PlugThere, "the newer plug waits for the charger's trial");
        check(p.ms - plugged < 1000, "the newer plug waited too long");
        check(p.stays(Side, 20000), "left the newer plug");
    }
    {   // A charger alone never holds the lines: with nothing at the side they go back to where they were, too.
        gCase = "plugs: a charger alone";
        Plugs p;
        p.dp = p.ucsi = true;
        p.begin(Automatic);
        p.run(5000);
        check(p.moves == 0, "looked around though both connectors are known to be empty");
        p.plug(Bottom, Charger);
        check(p.movedWithin(2000) && p.c.now() == Bottom, "the charger gets its chance");
        check(p.movedWithin(5000) && p.c.now() == Side && p.lastWhy() == W::NothingAnswered, "back to the side");
        check(p.stays(Side, 600000), "the lines went to the charger again");
        p.plug(Side, Device);                                       // a keyboard comes later: it has the lines already
        check(p.stays(Side, 10000), "moved away from a keyboard");
    }
    {   // A charger at the bottom with the side unknown and empty: 3 s, then back, and the charger is never looked at again.
        gCase = "plugs: a charger, side unknown";
        Plugs p;
        p.dp = true;
        p.begin(Automatic);
        p.plug(Bottom, Charger);
        check(p.movedWithin(2000) && p.c.now() == Bottom && p.lastWhy() == W::PlugThere, "the charger gets its chance");
        check(p.movedWithin(5000) && p.c.now() == Side && p.lastWhy() == W::NothingAnswered, "back to the side");
        check(p.stays(Side, 600000), "the lines went to the charger again");
        p.plug(Side, Device);
        check(p.stays(Side, 10000), "moved away from a keyboard");
    }
    {   // A device at the bottom with the side unknown (no UCSI), then pulled: the lines go to the side and stay away from the empty bottom.
        gCase = "plugs: device at the bottom, side unknown";
        Plugs p;
        p.dp = true;
        p.begin(Automatic);
        p.plug(Bottom, Device);
        check(p.movedWithin(2000) && p.c.now() == Bottom && p.lastWhy() == W::PlugThere, "the device gets the lines");
        check(p.stays(Bottom, 60000), "left the device");
        p.plug(Bottom, Nothing);
        check(p.movedWithin(1000) && p.c.now() == Side && p.lastWhy() == W::PlugGone, "the lines do not go back when the plug is pulled");
        check(p.stays(Side, 60000), "looked at a connector reported empty");
        p.plug(Bottom, Device);
        check(p.movedWithin(2000) && p.c.now() == Bottom && p.lastWhy() == W::PlugThere, "the device gets the lines again");
    }
    {   // The firmware says the plug went before the root port sees it: the old answer does not keep the connector in the running.
        gCase = "plugs: detach seen by the firmware first";
        Plugs p;
        p.ucsi = true;
        p.ucsiDelay = 0;
        p.begin(Automatic);
        p.plug(Side, Device);
        p.run(5000);
        p.plug(Side, Nothing, 300);                                 // the report comes now, the root port keeps CCS and PED for 300 ms more
        p.run(2300);
        p.plug(Bottom, Device);
        check(p.movedWithin(2000) && p.c.now() == Bottom, "the device at the bottom gets the lines");
        p.plug(Bottom, Nothing);
        check(p.stays(Bottom, 20000), "moved onto a connector reported empty on the strength of an old answer");
    }
    {   // UCSI gives up: what it said is withdrawn. A keyboard at the side goes on answering; the bottom becomes unknown again.
        gCase = "plugs: UCSI withdrawn";
        Plugs p;
        p.dp = p.ucsi = true;
        p.begin(Automatic);
        p.plug(Side, Device);
        p.run(5000);
        p.withdraw(1);
        check(p.stays(Side, 10000), "left the keyboard when UCSI went");
        p.plug(Side, Nothing);
        p.plug(Bottom, Device);                                     // the DisplayPort driver still reports the bottom
        check(p.movedWithin(2000) && p.c.now() == Bottom && p.lastWhy() == W::PlugThere, "the device at the bottom gets the lines");
        // Both reported empty by UCSI, then UCSI goes: the connectors are unknown again and looking around resumes.
        Plugs q;
        q.ucsi = true;
        q.begin(Automatic);
        q.run(5000);
        check(q.moves == 0, "looked around though both connectors are reported empty");
        q.withdraw(1);
        q.plug(Bottom, Device);                                     // nobody reports it
        check(q.movedWithin(3000) && q.c.now() == Bottom && q.lastWhy() == W::Looking, "a device nobody reports is never found after UCSI went");
        check(q.stays(Bottom, 20000), "left it");
    }
    {   // The DisplayPort driver's channel goes while it had reported a monitor: UCSI's later reports are not shadowed by the stale monitor.
        gCase = "plugs: stale monitor withdrawn";
        Plugs p;
        p.dp = p.ucsi = true;
        p.begin(Automatic);
        p.plug(Side, Device);
        p.run(5000);
        p.plug(Bottom, Monitor);
        p.run(5000);
        check(p.moves == 0, "the monitor took the lines");
        p.withdraw(0);
        p.plug(Bottom, Nothing);
        p.run(2000);
        p.plug(Bottom, Device);                                     // UCSI says: a plug, not in an alternate mode
        check(p.movedWithin(2000) && p.c.now() == Bottom && p.lastWhy() == W::PlugThere, "a plain plug was still taken for the monitor");
    }
    {   // Both there at boot (the host comes up with the plugs in): the plain plug beats the monitor, two plain ones: the bottom.
        gCase = "plugs: both at boot";
        Plugs p;
        p.ucsi = true;
        p.plug(Bottom, Monitor);
        p.plug(Side, Device);
        p.run(1000);
        p.begin(Automatic);
        check(p.stays(Side, 20000), "the monitor's hub took the lines from a plug at boot");
        Plugs q;
        q.ucsi = true;
        q.plug(Bottom, Device);
        q.plug(Side, Device);
        q.run(1000);
        q.begin(Automatic);
        check(q.movedWithin(2000) && q.c.now() == Bottom && q.lastWhy() == W::PlugThere, "two plugs at boot: the bottom one");
        check(q.stays(Bottom, 20000), "left it");
    }
    {   // The monitor's first notice came just before the host was up: it still gets its moment to say "DisplayPort".
        gCase = "plugs: monitor notice just before begin";
        Plugs p;
        p.dp = true;
        p.run(1000);
        p.plug(Bottom, Monitor);
        p.run(100);
        p.plug(Side, Device);                                       // unknown to the sources: nothing says so
        p.begin(Automatic);
        p.run(500);
        check(p.moves == 0 || (p.moves == 1 && p.lastWhy() == W::MonitorThere), "moved onto a plug that had not settled");
        if (p.moves == 0) check(p.movedWithin(1500), "the lines never move to the monitor's hub");
        check(p.c.now() == Bottom && p.lastWhy() == W::MonitorThere && p.moves == 1, "the monitor's hub gets the lines, nothing else is known");
    }
    {   // The keyboard at the side, then another device at the bottom: the newest wins; pulled, back to the keyboard.
        gCase = "plugs: newest wins";
        Plugs p;
        p.ucsi = true;
        p.begin(Automatic);
        p.plug(Side, Device);
        p.run(10000);
        p.plug(Bottom, Device);
        check(p.movedWithin(2000) && p.c.now() == Bottom && p.lastWhy() == W::PlugThere, "the newest plug wins");
        check(p.stays(Bottom, 20000), "left the newest plug");
        p.plug(Bottom, Nothing);
        check(p.movedWithin(1000) && p.c.now() == Side && p.lastWhy() == W::PlugGone, "back to the keyboard");
    }
    {   // USB 3 at the bottom: evidence of a device there, not an order. Alone it gets the lines; a monitor's SuperSpeed hub does not beat a
        // keyboard at the side.
        gCase = "plugs: USB 3";
        Plugs p;
        p.begin(Automatic);
        p.usb3 = true;
        check(p.movedWithin(1000) && p.c.now() == Bottom && p.lastWhy() == W::PlugThere, "a USB 3 device alone is at the bottom");
        check(p.stays(Bottom, 20000), "left it");
        Plugs q;
        q.dp = q.ucsi = true;
        q.begin(Automatic);
        q.plug(Side, Device);
        q.run(5000);
        q.plug(Bottom, Monitor);
        q.usb3 = true;
        check(q.stays(Side, 20000), "a monitor's USB 3 hub took the lines from the keyboard");
        q.plug(Side, Nothing);
        check(q.movedWithin(1000) && q.c.now() == Bottom, "the lines do not go to the monitor's hub when the keyboard goes");
    }
    {   // A storage device on the lines is never left: a plug at the other connector waits for it to go.
        gCase = "plugs: storage holds";
        Plugs p;
        p.ucsi = true;
        p.begin(Automatic);
        p.plug(Side, Storage);
        p.run(5000);
        p.plug(Bottom, Device);
        check(p.stays(Side, 10000) && p.lastNote == W::Held && p.notes == 1, "a plug took the lines from a storage device");
        p.plug(Side, Nothing);
        check(p.movedWithin(1000) && p.c.now() == Bottom, "the plug does not get the lines once the storage device went");
    }
    {   // A charger found silent is pulled and a device plugged in its place between two looks: the device is new, and tried.
        gCase = "plugs: replug between looks";
        Plugs p;
        p.ucsi = true;
        p.ucsiDelay = 0;
        p.begin(Automatic);
        p.plug(Side, Device);
        p.run(5000);
        p.plug(Bottom, Charger);
        check(p.movedWithin(2000) && p.c.now() == Bottom, "the charger gets its chance");
        check(p.movedWithin(5000) && p.c.now() == Side, "back to the keyboard");
        p.at[Bottom] = Nothing; p.since[Bottom] = p.ms; p.feed();
        p.at[Bottom] = Device; p.since[Bottom] = p.ms; p.feed();    // both before the next look
        check(p.movedWithin(2000) && p.c.now() == Bottom && p.lastWhy() == W::PlugThere, "the device inherits the charger's silence");
        check(p.stays(Bottom, 20000), "left it");
    }
    {   // A look at a charger beside a monitor's SuperSpeed hub: what macOS has on the USB 3 pairs is not an answer from the side; the
        // charger's data line (CCS, no reset) does not pass either: 3 s, back, left alone. The first review's experiment.
        gCase = "plugs: a look at a charger beside a USB 3 hub";
        Plugs p;
        p.dp = true;
        p.begin(Automatic);
        p.plug(Bottom, Monitor);
        p.usb3 = true;
        check(p.movedWithin(2000) && p.c.now() == Bottom, "the monitor's hub gets the lines");
        p.plug(Side, Charger);
        check(p.movedWithin(4000) && p.c.now() == Side && p.lastWhy() == W::Peek, "the look");
        const uint64_t looked = p.ms;
        check(p.movedWithin(4000) && p.c.now() == Bottom && p.lastWhy() == W::NothingThere, "the charger kept the lines");
        check(p.ms - looked <= Connector::kAnswer + 100, "the look at the charger took longer than 3 s");
        check(p.stays(Bottom, 120000), "looked at the charger again");
    }
    {   // A look finds a device that answers its reset and never enumerates: it holds the lines for the old patience, then they go back
        // to the monitor's hub and the side is left alone for a long while.
        gCase = "plugs: a look at a mute device";
        Plugs p;
        p.dp = true;
        p.begin(Automatic);
        p.plug(Bottom, Monitor);
        check(p.movedWithin(2000) && p.c.now() == Bottom, "the monitor's hub gets the lines");
        p.plug(Side, MuteDevice);
        check(p.movedWithin(4000) && p.c.now() == Side && p.lastWhy() == W::Peek, "the look");
        check(p.movedWithin(35000) && p.c.now() == Bottom && p.lastWhy() == W::MonitorThere, "a mute device kept the lines");
        check(p.stays(Bottom, 120000), "looked at the mute device again");
    }
    {   // A storage device on the lines that UCSI, trusted, still reports as nothing (its next round has not come): a plug at the other
        // connector waits all the same; once the storage device is pulled (the root port sees it), the plug gets the lines.
        gCase = "plugs: storage behind a stale empty report";
        Plugs p;
        p.dp = p.ucsi = true;
        p.begin(Automatic);
        p.run(5000);
        check(p.moves == 0 && p.c.now() == Side, "moved though both connectors are reported empty");
        p.ucsiStuck[Side] = true;
        p.plug(Side, Storage);
        p.run(5000);
        p.plug(Bottom, Device);
        check(p.stays(Side, 10000) && p.lastNote == W::Held, "a plug pulled the lines from a storage device reported absent");
        p.plug(Side, Nothing);
        check(p.movedWithin(1000) && p.c.now() == Bottom && p.lastWhy() == W::PlugThere, "the plug does not get the lines once the storage device went");
    }
    {   // The monitor is pulled during a look: the lines do not go back to the connector reported empty; whatever comes to the side is found.
        gCase = "plugs: monitor pulled during a look";
        for (int charger = 0; charger < 2; ++charger) {
            Plugs p;
            p.dp = true;
            p.begin(Automatic);
            p.plug(Bottom, Monitor);
            check(p.movedWithin(2000) && p.c.now() == Bottom, "the monitor's hub gets the lines");
            if (charger) p.plug(Side, Charger);
            check(p.movedWithin(4000) && p.c.now() == Side && p.lastWhy() == W::Peek, "the look");
            p.run(200);
            p.plug(Bottom, Nothing);
            check(p.stays(Side, 5000), charger ? "went back to an empty bottom from a charger" : "went back to an empty bottom from nothing");
            p.plug(Side, Device);                                   // nobody reports it
            check(p.stays(Side, 10000), "left the device at the side");
            p.plug(Bottom, Monitor);
            check(p.stays(Side, 10000), "the monitor's hub took the lines from a device at the side that had answered");
        }
    }
    {   // A charger found silent is replaced by a device while the slower source still says "a plug": the quicker source saw it go and come,
        // and that is a new plug with a trial of its own.
        gCase = "plugs: replug behind a slow source";
        Plugs p;
        p.dp = p.ucsi = true;
        p.ucsiDelay = 20000;
        p.begin(Automatic);
        p.plug(Side, Device);
        p.run(25000);
        p.plug(Bottom, Charger);
        check(p.movedWithin(2000) && p.c.now() == Bottom, "the charger gets its chance");
        check(p.movedWithin(5000) && p.c.now() == Side && p.lastWhy() == W::NothingAnswered, "back to the keyboard");
        p.run(25000);                                               // UCSI says "a plug" by now, too
        p.plug(Bottom, Nothing);
        p.run(500);
        p.plug(Bottom, Device);                                     // UCSI still says "a plug": it never saw the charger go
        check(p.movedWithin(2000) && p.c.now() == Bottom && p.lastWhy() == W::PlugThere, "the device inherits the charger's silence");
        check(p.stays(Bottom, 20000), "left it");
    }
    {   // A report comes for what a look found connected and mute: the plug's time to answer runs from when the look found it, not from the
        // report, so the monitor's hub is not without its lines for twice the time.
        gCase = "plugs: a report during a look";
        Plugs p;
        p.dp = p.ucsi = true;
        p.weakUcsi();
        p.ucsiStuck[Side] = true;                                   // the side: unknown
        p.begin(Automatic);
        p.plug(Bottom, Monitor);
        check(p.movedWithin(3000) && p.c.now() == Bottom, "the monitor's hub gets the lines");
        p.plug(Side, Charger);
        check(p.movedWithin(4000) && p.c.now() == Side && p.lastWhy() == W::Peek, "the look");
        const uint64_t looked = p.ms;
        p.run(2600);
        p.ucsiTrust[Side] = true;                                   // UCSI reports the side now: a plug
        p.ucsiStuck[Side] = false;
        p.since[Side] = p.ms - p.ucsiDelay;
        check(p.movedWithin(1000) && p.c.now() == Bottom && p.lastWhy() == W::NothingAnswered, "the report restarted the 3 s");
        check(p.ms - looked <= Connector::kAnswer + Connector::kMoved + 150, "the look and the trial added up");
    }
    {   // A late round confirms a keyboard that has been answering for a while, after a newer plug won the lines: the keyboard is not newer.
        gCase = "plugs: a late round confirms an old plug";
        Plugs p;
        p.dp = p.ucsi = true;
        p.weakUcsi();
        p.ucsiStuck[Side] = true;
        p.begin(Automatic);
        p.plug(Side, Keyboard);                                     // nobody reports it; the lines are there, it answers
        p.run(10000);
        check(p.c.now() == Side, "the keyboard is not on the lines");
        p.plug(Bottom, Device);
        check(p.movedWithin(2000) && p.c.now() == Bottom && p.lastWhy() == W::PlugThere, "the newer plug does not win");
        p.run(2000);
        p.ucsiTrust[Side] = true;
        p.ucsiStuck[Side] = false;                                  // the round that finds the keyboard
        p.since[Side] = p.ms - p.ucsiDelay;
        check(p.stays(Bottom, 10000), "the old keyboard, reported late, counted as the newer plug");
    }
    {   // A charger found mute by a look is avoided; a reported change there ends the avoidance: a device reported in its place gets the
        // lines, and after that one goes, a device nobody reports is found by the looks again.
        gCase = "plugs: avoidance ends with a reported change";
        Plugs p;
        p.dp = p.ucsi = true;
        p.weakUcsi();
        p.ucsiStuck[Side] = true;
        p.begin(Automatic);
        p.plug(Bottom, Monitor);
        check(p.movedWithin(3000) && p.c.now() == Bottom, "the monitor's hub gets the lines");
        p.plug(Side, Charger);
        check(p.movedWithin(4000) && p.c.now() == Side && p.lastWhy() == W::Peek, "the look");
        check(p.movedWithin(4000) && p.c.now() == Bottom && p.lastWhy() == W::NothingThere, "back from the charger");
        p.ucsiTrust[Side] = true;
        p.ucsiStuck[Side] = false;
        p.plug(Side, Device);                                       // reported
        check(p.movedWithin(2000) && p.c.now() == Side && p.lastWhy() == W::PlugThere, "a reported device at the avoided side is not taken");
        p.plug(Side, Nothing);
        check(p.movedWithin(2000) && p.c.now() == Bottom, "not back to the monitor's hub");
        p.ucsiTrust[Side] = false;
        p.ucsiStuck[Side] = true;
        p.view[Side][1] = 0;
        p.board.report(Side, 1, -1, 0, p.ms);                       // UCSI goes weak on the side again (a nothing nobody trusts)
        p.plug(Side, Device);                                       // nobody reports it
        const uint64_t plugged = p.ms;
        while (p.ms - plugged < Connector::kVisitMax + 5000 && !(p.c.now() == Side && p.lastWhy() == W::Peek && p.ms > p.lastMove + 2000)) p.tick();
        check(p.c.now() == Side && p.lastWhy() == W::Peek, "the old avoidance hides the new device");
    }
    {   // A monitor's hub with something macOS drives on it (an Ethernet adapter) is never left for a look; one with a device nothing
        // drives (a billboard) is.
        gCase = "plugs: looks and a hub in use";
        for (int inUse = 0; inUse < 2; ++inUse) {
            Plugs p;
            p.dp = true;
            p.begin(Automatic);
            p.plug(Bottom, inUse ? MonitorWithEthernet : MonitorWithBillboard);
            check(p.movedWithin(2000) && p.c.now() == Bottom, "the monitor's hub gets the lines");
            p.plug(Side, Device);
            if (inUse) check(p.stays(Bottom, 60000), "left an adapter in use for a look elsewhere");
            else check(p.movedWithin(Connector::kVisitMax + 5000) && p.c.now() == Side && p.lastWhy() == W::Peek, "a billboard device held the looks");
        }
    }
    {   // The same report twice is one plug: no new arrival, no new time.
        gCase = "plugs: a report repeated";
        PlugBoard board = {};
        Connector::Look l = {};
        board.report(Bottom, 0, 1, 1, 1000);
        board.merge(&l, 2000, nullptr);
        check(l.present == 1 && l.monitor == 1 && l.arrivedAt[Bottom] == 1000 && !l.replug, "the first report");
        board.report(Bottom, 0, 1, 1, 3000);
        board.report(Bottom, 0, 1, 0, 3500);
        board.merge(&l, 4000, nullptr);
        check(l.present == 1 && l.arrivedAt[Bottom] == 1000 && !l.replug, "a repeated report counted as a new plug");
        board.report(Bottom, 0, 0, 0, 5000);
        board.report(Bottom, 0, 1, 0, 5100);
        board.merge(&l, 6000, nullptr);
        check(l.present == 1 && l.arrivedAt[Bottom] == 5100 && l.replug == 1, "a plug that went and came between two looks is not new");
        // A second source confirming the plug is no new arrival either; a withdrawal and a report again is a confirmation, not a replug.
        board.report(Bottom, 1, 1, 0, 7000);
        board.merge(&l, 8000, nullptr);
        check(l.present == 1 && !l.replug, "a confirmation counted as a replug");
        board.report(Bottom, 1, -1, 0, 9000);
        board.merge(&l, 9500, nullptr);
        board.report(Bottom, 1, 1, 0, 10000);
        board.merge(&l, 11000, nullptr);
        check(l.present == 1 && !l.replug, "a report after a withdrawal counted as a replug");
    }
    {   // Random plugging, every mix of sources: a storage device on the lines is never left while the root port shows its plug, a fixed
        // choice never moves, and nothing breaks (the sanitizers watch).
        gCase = "plugs: random plugging";
        uint32_t seed = 12345;
        const auto rnd = [&](uint32_t n) {seed = seed * 1103515245u + 12345u; return (seed >> 16) % n;};
        for (int round = 0; round < 12; ++round) {
            Plugs p;
            p.dp = rnd(2);
            p.ucsi = rnd(2);
            if (rnd(2)) p.weakUcsi();
            p.ucsiStuck[0] = rnd(4) == 0;
            p.ucsiStuck[1] = rnd(4) == 0;
            p.ucsiDelay = rnd(3) == 0 ? 10000 : 100;
            const unsigned mode = round % 4 == 3 ? Side : Automatic;
            p.begin(mode);
            for (int event = 0; event < 60; ++event) {
                const unsigned k = rnd(2);
                static const What things[] = {Nothing, Nothing, Device, Keyboard, Storage, Charger, MuteDevice, Monitor, MonitorWithKeyboard, MonitorWithEthernet};
                p.plug(k, k == Side && isMonitor(things[rnd(10)]) ? Device : things[rnd(10)], rnd(3) == 0 ? 300 : 0);
                if (rnd(5) == 0) p.usb3 = !p.usb3;
                const uint64_t until = p.ms + 200 + rnd(20000);
                while (p.ms < until) {
                    const unsigned before = p.c.now();
                    const bool storageOnLines = p.at[before] == Storage && p.ms >= p.since[before] + p.enumMs[before] && p.ms >= p.lastMove + p.enumMs[before];
                    p.tick();
                    if (storageOnLines && p.c.now() != before) check(false, "a storage device was left");
                    if (mode != Automatic && p.c.now() != Side) check(false, "a fixed choice moved");
                }
            }
        }
    }
    {   // A fixed choice never follows the reports.
        gCase = "plugs: fixed";
        Plugs p;
        p.ucsi = true;
        p.begin(Side);
        p.plug(Bottom, Device);
        check(p.stays(Side, 20000) && p.moves == 0, "a fixed choice followed a plug");
    }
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

    connectorsLooking();
    connectorsPlugs();
    printf(gFailures ? "%d FAILED\n" : "all passed\n", gFailures);
    return gFailures ? 1 : 0;
}

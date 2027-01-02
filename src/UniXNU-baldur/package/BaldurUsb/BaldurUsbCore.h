// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// The controller's hardware side: power domain, clocks, both PHYs, the core's reset and its host role. It may be found in any state: running
// as fastboot's device, stopped, or without power. A register behind the power domain is read only after powered() said yes, because an
// access to a block without clock stops the machine at once and leaves no log. Whatever fails is undone and the controller stays off.
#include "BaldurUsbBoard.h"
#include "BaldurUsbIo.h"

namespace {

constexpr uint32_t kRunStop = 1u << 31, kCoreReset = 1u << 30, kDeviceHalted = 1u << 22;
constexpr uint32_t kRoleHost = 1, kRoleDevice = 2;

class Controller {
    Window gcc_ = {}, gccSs_ = {}, gccHs_ = {}, tcsr_ = {}, core_ = {}, wrap_ = {}, hsPhy_ = {}, ssPhy_ = {}, turnPin_ = {},
           allowed_ = {};
    static constexpr uint32_t kBranches[] = {ClkCfgNoc, ClkAggre, ClkMaster, ClkSleep, ClkUtmi};
    static constexpr unsigned kBranchCount = sizeof kBranches / sizeof kBranches[0];
    uint32_t foundBranch_[kBranchCount] = {}, foundRefClkHs_ = 0, foundDomain_ = 0, foundSsDomain_ = 0;
    bool taken_ = false, superSpeed_ = false, operational_ = false;

    bool branchOn(const Window &gcc, uint32_t at, const char *name)
    {
        gcc.set(at, 1);
        // One under hardware gating (bit 1) may read as halted although it answers; Linux does not wait for it either.
        if ((gcc.get(at) & 2u) || gcc.wait(at, kRunning, 0, 10000, 10)) return true;
        usb_log("clock %s stays off (%08x)", name, gcc.get(at));
        return false;
    }

    static bool domainOn(const Window &gcc, uint32_t domain, uint32_t state)
    {
        const uint32_t found = gcc.get(domain);
        if (!(found & 1u) && (found & kRunning)) return true;
        gcc.clear(domain, 1);
        return gcc.wait(state, 1u << 16, 1u << 16, 5000, 10) || gcc.wait(domain, kRunning, kRunning, 1000, 10);
    }

    // Enabled and running. One under hardware gating (bit 1) reads as halted while nothing uses it.
    static bool runs(uint32_t branch) {return (branch & 1u) && (!(branch & kRunning) || (branch & 2u));}

    // The clock's source and divider; the update bit clears itself when the change is through.
    bool rate(uint32_t rcg, uint32_t wanted, const char *name)
    {
        constexpr uint32_t bits = 0x71f;
        const uint32_t found = gcc_.get(rcg + 4);
        if ((found & bits) == wanted || (!wanted && (found & bits) == 1)) return true;      // a divider of 0 and of 1 are both "/ 1"
        gcc_.change(rcg + 4, bits, wanted);
        gcc_.set(rcg, 1);
        const bool ok = gcc_.wait(rcg, 1, 0, 500, 5);
        usb_log("%s clock source %08x -> %08x%s", name, found, gcc_.get(rcg + 4), ok ? "" : " NOT TAKEN");
        return ok;
    }

    // Which clock the core takes as its USB 3 PIPE clock: the USB 2 PHY's (no USB 3 PHY needed) or the USB 3 PHY's.
    void pipeFromUsb2(bool usb2) const
    {
        constexpr uint32_t gate = 1u << 8, select = 1u << 0 | 1u << 3;
        wrap_.set(WrapGeneral, gate);
        usb_pause(100);
        if (usb2) wrap_.set(WrapGeneral, select);
        else wrap_.clear(WrapGeneral, select);
        usb_pause(100);
        wrap_.clear(WrapGeneral, gate);
    }

    void keepPhysAwake() const      // snps,dis_u2_susphy-quirk, dis_enblslpm, dis_u3_susphy-quirk
    {
        core_.clear(GUSB2PHYCFG, 1u << 6 | 1u << 8);
        core_.clear(GUSB3PIPECTL, 1u << 17);
    }

    void hsPhyInit()
    {
        gccHs_.set(0, 1);
        usb_pause(150);
        gccHs_.clear(0, 1);
        usb_pause(150);
        unsigned different = 0;
        for (const PhyStep &step : kHsPhyInit) {
            hsPhy_.change(step.at, step.mask, step.value);
            different += (hsPhy_.get(step.at) & step.mask) != step.value;
        }
        usb_log("USB 2 PHY set up, %u of %u values read back differently", different, unsigned(sizeof kHsPhyInit / sizeof kHsPhyInit[0]));
    }

    bool resetCore(const char *when) const
    {
        core_.put(DCTL, (core_.get(DCTL) & ~(kRunStop | 0xfu << 5)) | kCoreReset);
        const bool ok = core_.wait(DCTL, kCoreReset, 0, 200000, 20000);
        usb_pause(50000);                                       // DWC_usb31 needs this after the bit went away
        if (!ok) usb_log("core reset (%s) does not finish: DCTL %08x", when, core_.get(DCTL));
        return ok;
    }

    void ssPhyDown()
    {
        ssPhy_.set(PcsReset, 1);
        ssPhy_.clear(PcsStart, 3);
        ssPhy_.clear(PcsPower, 1);
        (void)ssPhy_.get(PcsPower);
        ssClocksOff();
    }

    void ssClocksOff()              // no access to the PHY after this
    {
        gccSs_.set(SsPhyReset, 1);
        gccSs_.set(SsCommonReset, 1);
        gcc_.clear(ClkPipe, 1);
        gcc_.clear(ClkComAux, 1);
        tcsr_.clear(RefClkSs, 1);
        gcc_.clear(ClkAux, 1);
        if (foundSsDomain_ & 1u) gccSs_.set(SsDomain, 1);
        superSpeed_ = false;
    }

    // The USB 3 PHY (bottom connector). false: it stays off and the port is a USB 2 port.
    bool ssPhyUp()
    {
        if (!gccSs_.open(kGccSsPa, 0x1000) || !turnPin_.open(kTurnPinPa, 0x1000) || !ssPhy_.open(kSsPhyPa, kSsPhyBytes)) return false;
        const uint32_t turned = turnPin_.get(4) & 1u;
        foundSsDomain_ = gccSs_.get(SsDomain);
        usb_log("USB 3 PHY as found: domain %08x, resets %08x %08x, clocks %08x %08x %08x from %u, reference %08x, plug %s", foundSsDomain_,
                gccSs_.get(SsPhyReset), gccSs_.get(SsCommonReset), gcc_.get(ClkAux), gcc_.get(ClkComAux), gcc_.get(ClkPipe),
                gcc_.get(PipeSource) & 3u, tcsr_.get(RefClkSs), turned ? "upside down" : "upright");
        usb_flush();
        if (!rate(RcgAux, 0, "USB 3 aux")) return false;
        gcc_.clear(PipeSource, 3);
        if (gcc_.get(PipeSource) & 3u) return false;
        if (!domainOn(gccSs_, SsDomain, SsDomainState)) {
            usb_log("USB 3 PHY: no power (%08x %08x)", gccSs_.get(SsDomain), gccSs_.get(SsDomainState));
            if (foundSsDomain_ & 1u) gccSs_.set(SsDomain, 1);
            return false;
        }
        gccSs_.set(SsPhyReset, 1);
        gccSs_.set(SsCommonReset, 1);
        usb_pause(20);
        gccSs_.clear(SsPhyReset, 1);
        gccSs_.clear(SsCommonReset, 1);
        usb_pause(20);
        bool ok = branchOn(gcc_, ClkAux, "USB 3 aux");
        tcsr_.set(RefClkSs, 1);
        usb_pause(10);
        ok = branchOn(gcc_, ClkComAux, "USB 3 com aux") && ok;
        gcc_.set(ClkPipe, 1);                                   // runs once the PHY's own PLL does
        if (!ok) {
            ssClocksOff();
            return false;
        }
        ssPhy_.set(ComPower, 1);
        ssPhy_.set(ComResets, 0x3f);
        ssPhy_.put(ComTypeC, 2u | turned);
        ssPhy_.put(ComMode, 1);                                 // USB 3 only, no DisplayPort
        ssPhy_.clear(ComResets, 0xc);
        ssPhy_.clear(ComSwi, 3);
        ssPhy_.clear(ComSwReset, 1);
        ssPhy_.set(PcsPower, 1);
        unsigned different = 0;
        for (const auto &row : kSsPhyInit) {
            ssPhy_.put(row[0], row[1]);
            different += (ssPhy_.get(row[0]) & 0xff) != row[1];
        }
        ssPhy_.clear(PcsReset, 1);
        ssPhy_.set(PcsStart, 3);
        ok = ssPhy_.wait(PcsStatus, 1u << 6, 0, 10000, 200);
        if (ok) (void)gcc_.wait(ClkPipe, kRunning, 0, 1000, 10);    // Linux does not rely on this bit for this clock: only for the log
        usb_log("USB 3 PHY %s: status %08x, pipe clock %08x, %u values read back differently", ok ? "up" : "NOT READY",
                ssPhy_.get(PcsStatus), gcc_.get(ClkPipe), different);
        if (!ok) {
            ssPhyDown();
            return false;
        }
        pipeFromUsb2(false);
        superSpeed_ = true;
        return true;
    }

public:
    uint32_t id = 0, version = 0;

    bool open()
    {
        return gcc_.open(kGccUsbPa, 0x1000) && gccHs_.open(kGccHsPa, 0x1000) && tcsr_.open(kTcsrPa, 0x1000) &&
            allowed_.open(kAllowedPa, 0x1000) && core_.open(kCorePa, kCoreBytes) && wrap_.open(kWrapPa, 0x1000) &&
            hsPhy_.open(kHsPhyPa, 0x1000);
    }

    bool superSpeed() const {return superSpeed_;}
    const Window &registers() const {return core_;}

    bool powered() const            // the core, its wrapper and the xHCI may be accessed
    {
        const uint32_t master = gcc_.get(ClkMaster);
        return allowed_.get(0) == kAllowed && (gcc_.get(UsbDomain) & kRunning) && !(gcc_.get(UsbReset) & 1u) && (master & 1u) &&
            !(master & kRunning) && runs(gcc_.get(ClkCfgNoc)) && runs(gcc_.get(ClkAggre));
    }

    // Reads only.
    void look(const char *when) const
    {
        usb_log("%s: domain %08x %08x, reset %08x, noc clocks %08x %08x, USB 2 PHY reset %08x reference %08x", when, gcc_.get(UsbDomain),
                gcc_.get(UsbDomainState), gcc_.get(UsbReset), gcc_.get(ClkCfgNoc), gcc_.get(ClkAggre), gccHs_.get(0), tcsr_.get(RefClkHs));
        usb_log("%s: clocks master %08x (source %08x %08x), sleep %08x, utmi %08x (source %08x %08x), allowed %x", when, gcc_.get(ClkMaster),
                gcc_.get(RcgMaster), gcc_.get(RcgMaster + 4), gcc_.get(ClkSleep), gcc_.get(ClkUtmi), gcc_.get(RcgUtmi), gcc_.get(RcgUtmi + 4),
                allowed_.get(0));
        if (!powered()) {
            usb_log("%s: the controller has no power or no clock, its own registers are left alone", when);
            return;
        }
        usb_flush();
        usb_log("%s: core %08x version %08x hardware %08x %08x %08x, GCTL %08x GSTS %08x DCTL %08x DSTS %08x", when, core_.get(GSNPSID),
                core_.get(GVERNUMBER), core_.get(GHWPARAMS0), core_.get(GHWPARAMS1), core_.get(GHWPARAMS3), core_.get(GCTL), core_.get(GSTS),
                core_.get(DCTL), core_.get(DSTS));
        usb_log("%s: PHYs %08x %08x, GUCTL %08x %08x GFLADJ %08x, wrapper %08x %08x %08x", when, core_.get(GUSB2PHYCFG),
                core_.get(GUSB3PIPECTL), core_.get(GUCTL), core_.get(GUCTL1), core_.get(GFLADJ), wrap_.get(WrapGeneral), wrap_.get(WrapHsPhy),
                wrap_.get(WrapSsPhy));
    }

    // Power and clocks on, the block reset. After true the core's registers answer.
    bool powerUp()
    {
        if (allowed_.get(0) != kAllowed) {
            usb_log("the firmware has switched the controller off (%x)", allowed_.get(0));
            return false;
        }
        foundDomain_ = gcc_.get(UsbDomain);
        for (unsigned i = 0; i < kBranchCount; ++i) foundBranch_[i] = gcc_.get(kBranches[i]);
        foundRefClkHs_ = tcsr_.get(RefClkHs);
        taken_ = true;
        if (powered()) stopDevice();                            // no transfer may be under way when the block is reset
        if (!domainOn(gcc_, UsbDomain, UsbDomainState)) {
            usb_log("the power domain does not come up (%08x %08x)", gcc_.get(UsbDomain), gcc_.get(UsbDomainState));
            return false;
        }
        gcc_.set(UsbReset, 1);
        usb_pause(20);
        gcc_.clear(UsbReset, 1);
        usb_pause(20);
        static const char *const names[kBranchCount] = {"cfg noc", "aggre noc", "master", "sleep", "utmi"};
        for (unsigned i = 0; i < kBranchCount; ++i) {
            if (!branchOn(gcc_, kBranches[i], names[i])) return false;
        }
        if (!rate(RcgMaster, kMaster200MHz, "master") || !rate(RcgUtmi, 0, "utmi")) return false;
        tcsr_.set(RefClkHs, 1);
        usb_pause(2000);
        return powered();
    }

    // The core stopped, both PHYs prepared, the core reset. After true it is a silent device.
    bool initialise()
    {
        id = core_.get(GSNPSID);
        version = core_.get(GVERNUMBER);
        const uint32_t kind = id >> 16;
        if (kind != 0x5533 && kind != 0x3331 && kind != 0x3332) {
            usb_log("not a DWC3 controller: %08x", id);
            return false;
        }
        stopDevice();
        pipeFromUsb2(true);
        core_.change(GCTL, 3u << 12, kRoleDevice << 12);
        keepPhysAwake();
        hsPhyInit();
        usb_pause(1000);
        if (!resetCore("first")) return false;
        keepPhysAwake();
        return true;
    }

    void stopDevice() const
    {
        core_.clear(DCTL, kRunStop);
        (void)core_.wait(DSTS, kDeviceHalted, kDeviceHalted, 100000, 1000);
        core_.put(DEVTEN, 0);
        core_.put(DALEPENA, 0);
        core_.put(GEVNTSIZ, kRunStop);                          // the device side's interrupt is masked, no event buffer
    }

    // The host role, up to a stopped and reset xHCI without DMA. superSpeed asks for the USB 3 PHY as well.
    bool enterHost(bool superSpeed)
    {
        stopDevice();
        if (superSpeed && !ssPhyUp()) usb_log("no USB 3 PHY: the bottom connector is a USB 2 port too");
        if (!resetCore("before the host role")) {
            if (!superSpeed_) return false;
            usb_log("once more without the USB 3 PHY");
            pipeFromUsb2(true);
            ssPhyDown();
            if (!resetCore("without USB 3")) return false;
        }
        core_.change(GCTL, 3u << 12, kRoleHost << 12);          // DWC_usb31 from 1.90a on wants no reset between the roles
        keepPhysAwake();
        // Resume terminations and a gap of one more unit between high speed packets; 24 and 31 as Linux sets them for this version. No
        // retries inside the controller (GUCTL3). The gap and the retries: this tablet's own dwc3-msm.ko, dwc3_otg_start_host().
        core_.change(GUCTL1, 7u << 21, 1u << 21 | 1u << 10 | 1u << 24 | 1u << 31);
        core_.set(GUCTL3, 1u << 16);
        core_.clear(GUSB3PIPECTL, 1u << 27);
        if (superSpeed_ && (core_.get(GHWPARAMS3) & 3u) == 1) core_.set(LLUCTL0, 1u << 10);     // a 5 Gbit/s PHY only
        hsPhy_.set(kHsPhyDisconnect, 0x10);
        if ((core_.get(GHWPARAMS1) >> 24) & 3u) core_.set(GCTL, 1); // snps,disable-clk-gating
        wrap_.clear(WrapHsPhy, 1u << 20 | 1u << 28);            // the device role's "a computer supplies 5 V" override
        wrap_.clear(WrapSsPhy, 1u << 24);
        const bool host = (core_.get(GSTS) & 3u) == 1;
        operational_ = true;
        const bool stopped = stopHost();
        usb_log("host role %s, xHCI %s: GCTL %08x GSTS %08x GUCTL1 %08x PHYs %08x %08x", host ? "on" : "NOT ON", stopped ? "reset" : "NOT RESET",
                core_.get(GCTL), core_.get(GSTS), core_.get(GUCTL1), core_.get(GUSB2PHYCFG), core_.get(GUSB3PIPECTL));
        return host && stopped;
    }

    // xHCI: stopped, then reset. No DMA after this.
    bool stopHost() const
    {
        const uint32_t op = core_.get(0) & 0xff;                // CAPLENGTH
        if (op < 0x20 || op > 0x100) return false;
        core_.clear(op, 1);
        (void)core_.wait(op + 4, 1, 1, 50000, 1000);
        core_.put(op, 2);
        usb_pause(1000);
        return core_.wait(op, 2, 0, 200000, 1000) && core_.wait(op + 4, 1u << 11, 0, 200000, 1000);
    }

    // Back to where it was found: stopped, as a device, and without power if it had none.
    // everything: nothing of it stays on, for a sleep. Else it is left as it was found, which on this tablet is without power but with its clocks switched on.
    void shutDown(bool everything = false)
    {
        if (!taken_) return;
        if (powered()) {
            if (operational_) (void)stopHost();
            core_.change(GCTL, 3u << 12, kRoleDevice << 12);
            stopDevice();
            pipeFromUsb2(true);
            if (superSpeed_) ssPhyDown();
        }
        operational_ = false;
        if (everything || !(foundRefClkHs_ & 1u)) tcsr_.clear(RefClkHs, 1);
        for (unsigned i = kBranchCount; i-- > 0;) {
            if (everything || !(foundBranch_[i] & 1u)) gcc_.clear(kBranches[i], 1);
        }
        if (everything || (foundDomain_ & 1u)) gcc_.set(UsbDomain, 1);
        taken_ = false;
        usb_log("the controller is off again (domain %08x, master clock %08x)", gcc_.get(UsbDomain), gcc_.get(ClkMaster));
    }
};

}  // namespace

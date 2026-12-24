// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// The DisplayPort link: PHY, clocks, AUX channel, monitor's capabilities and EDID, training, the picture's timing on the link.
//
// From UniXNU-iceland package/dp/IcelandDp.c (ed9dc17), which has shown pictures on the same chip up to HBR2 on two lanes. New here: HBR3 and four lanes
// (values: Linux phy-qcom-qmp-combo.c and dp_ctrl.c, facts; that kernel runs HBR3 on four lanes on this tablet), two pixels a clock.
//
// Two rules hold everywhere. A register whose clock may be off is not touched: writing the link block without its clock has stopped this tablet for
// good. And between any two steps the monitor may be gone: `gone` is asked before every AUX transfer, so that nothing waits for a monitor that left.
#include "BaldurDpBoard.h"
#include "BaldurDpIo.h"
#include "BaldurDpModes.h"
#include "BaldurDpSwitch.h"

namespace {

enum : int {kFine = 0, kNoAnswer = -1, kRefusedByMonitor = -2, kShort = -3, kGone = -4, kPhyError = -5};

struct Link {
    Window ahb, link, pixel, phy, cc, gccUsb, gccAux, gccDisp, tcsr;
    SidebandSwitch sideband;
    Journal<160> found;
    bool (*gone)(void *);
    void *context;

    // what has been done, to be undone in the opposite order
    bool phyPowered, phyTaken, controllerUp, auxClockOn, linkClocks, pixelClock, mainLink, streaming, sinkTouched;
    bool streamed;                                                  // a picture or the idle pattern went over the link since the last reset under the link clock
    bool reversed, wide;
    uint32_t foundPhyDomain, foundCom[6], foundPower, foundBias, foundMask, foundAux[10], foundReset, auxFailures;
    unsigned pinLanes, rate, lanes, rateLimit;                      // the trained link; the limit from the boot argument
    uint8_t dpcd[16], edid[kEdidBytes], voltage, emphasis;
    uint32_t edidBytes, tmdsKhz;
    bool branch;                                                    // an adapter (HDMI or so) is between us and the monitor

    static bool runs(uint32_t branchWord) {return !(branchWord & kBranchOff);}
    bool left() const {return gone && gone(context);}

    bool open()
    {
        return ahb.open(kAhb, 0x400) && link.open(kLink, 0x400) && pixel.open(kPixel, 0x400) && phy.open(kPhy, 0x4000) && cc.open(kDispCc, 0xa000) &&
               gccUsb.open(kGccUsb, 0x1000) && gccAux.open(kGccUsbAux, 0x1000) && gccDisp.open(kGccDisp, 0x1000) && tcsr.open(kTcsr, 0x1000) &&
               sideband.open();
    }

    // Reads only, and only clock controllers.
    void look()
    {
        dp_log("clocks found: display ahb %08x, domain %08x, mdp %08x, ahb %08x, aux %08x, link %08x, pixel %08x", gccDisp.get(kDispAhb), cc.get(kCcDomain),
               cc.get(kCcMdp), cc.get(kCcAhb), cc.get(kCcAux), cc.get(kCcLink), cc.get(kCcPixel));
        dp_log("combo PHY found: domain %08x, aux %08x, com aux %08x, reference %08x, resets %08x %08x", gccUsb.get(kUsbDomain), gccAux.get(kUsbAux),
               gccAux.get(kUsbComAux), tcsr.get(kReference), gccUsb.get(kUsbResetA), gccUsb.get(kUsbResetB));
    }

    // ---- clocks ------------------------------------------------------------------------------------------------------------------------

    bool displayAwake()
    {
        return runs(gccDisp.get(kDispAhb)) && (cc.get(kCcDomain) & kDomainOn) && runs(cc.get(kCcAhb)) && runs(cc.get(kCcMdp));
    }
    bool branchOn(uint32_t at)
    {
        cc.set(at, 1);
        return cc.wait(at, kBranchOff, 0, 1000, 5);
    }
    void branchOff(uint32_t at)
    {
        cc.clear(at, 1);
        (void)cc.wait(at, kBranchOff, kBranchOff, 1000, 5);
    }
    bool rootUpdate(uint32_t at)
    {
        cc.set(at, 1);
        return cc.wait(at, 1, 0, 1000, 5);
    }
    // The root's registers back to what was found (the crystal), before its branches go off and the PLL behind it stops. A root takes a new
    // source only while it runs: when the branch is off already, the root is held on for the switch (bit 1, as Linux clk_rcg2_shared_disable
    // does; MiaM1ku 0a96f51 parks the roots so). Nothing was written: nothing is switched.
    void rootBack(uint32_t root, uint32_t branchAt)
    {
        if (!found.undo(cc, true, root, 0x14)) return;
        const bool hold = !runs(cc.get(branchAt)) && !(cc.get(root) & 2);
        if (hold) cc.set(root, 2);
        (void)rootUpdate(root);
        if (hold) cc.clear(root, 2);
    }

    bool auxClock()
    {
        if (!displayAwake()) {
            dp_log("the display controller's clocks are off, nothing is touched");
            return false;
        }
        if (runs(cc.get(kCcAux))) return true;
        const uint32_t config = cc.get(kCcAuxRoot + 4);
        if (config & 0x700) {                                       // not the 19.2 MHz crystal
            found.put(cc, kCcAuxRoot + 4, (config & ~0x71fu) | 1);
            (void)rootUpdate(kCcAuxRoot);
        }
        auxClockOn = true;
        return branchOn(kCcAux);
    }

    // ---- PHY, as far as the AUX channel needs it -----------------------------------------------------------------------------------------

    static constexpr uint32_t kBothTx[2] = {kTxA, kTxB};
    static constexpr uint8_t kSteps[4] = {1, 5, 1, 9}, kZeroes[10] = {0x20, 0x28, 0x30, 0x38, 0x3c, 0x40, 0x44, 0x48, 0x50, 0x58};
    static constexpr uint32_t kCom[6] = {kComMode, kComReset, kComPower, kComSwi, kComTypeC, kComOverride};

    bool phyAwake() {return (gccUsb.get(kUsbDomain) & kDomainOn) && runs(gccAux.get(kUsbAux)) && runs(gccAux.get(kUsbComAux));}
    void auxPart()
    {
        phy.put(kPhyPower, 0x67);
        phy.put(kBias, 0x17);
        for (unsigned i = 0; i < 10; ++i) phy.put(kPhyAux + 4 * i, kAuxSetting[i]);
        phy.put(kPhyAuxMask, 0x1f);
    }
    // In the order of the tablet's own driver (msm_drm.ko, by MiaM1ku 0a96f51): the block held in reset while the plug's orientation is set, the
    // power-down bit set after the reset is released. Linux only releases the reset that power-on left asserted; this PHY is found up on the
    // tablet (nothing resets it between two plugs), and the orientation set before the reset was lost.
    void common(bool everything)
    {
        phy.set(kComOverride, everything ? 0x3f : 3);
        phy.put(kComMode, pinLanes == 4 ? 2 : (foundCom[0] & 1) | 2);   // four lanes: none is left for USB 3
        phy.set(kComReset, 1);
        dp_pause(10);
        phy.put(kComTypeC, 2u | (reversed ? 1 : 0));
        phy.clear(kComSwi, 3);
        phy.clear(kComReset, 1);
        phy.set(kComPower, 1);
        phy.clear(kComOverride, 3);
    }
    bool phyForAux()
    {
        foundPhyDomain = gccUsb.get(kUsbDomain);
        if (!phyAwake()) {
            phyPowered = true;
            if (!(foundPhyDomain & kDomainOn)) {
                gccUsb.put(kUsbDomain, foundPhyDomain & ~1u);
                if (!gccUsb.wait(kUsbDomain + 4, 1u << 16, 1u << 16, 5000, 10) && !gccUsb.wait(kUsbDomain, kDomainOn, kDomainOn, 1000, 10)) {
                    dp_log("the PHY's power domain does not come up (%08x)", gccUsb.get(kUsbDomain));
                    return false;
                }
            }
            gccUsb.set(kUsbResetA, 1);
            gccUsb.set(kUsbResetB, 1);
            dp_pause(20);
            gccUsb.clear(kUsbResetA, 1);
            gccUsb.clear(kUsbResetB, 1);
            dp_pause(20);
            gccAux.set(kUsbAux, 1);
            tcsr.set(kReference, 1);
            dp_pause(10);
            gccAux.set(kUsbComAux, 1);
            for (unsigned i = 0; i < 100 && !phyAwake(); ++i) dp_pause(10);
            if (!phyAwake()) {
                dp_log("a PHY clock stays off: domain %08x, aux %08x, com aux %08x", gccUsb.get(kUsbDomain), gccAux.get(kUsbAux), gccAux.get(kUsbComAux));
                return false;
            }
        }
        for (unsigned i = 0; i < 6; ++i) foundCom[i] = phy.get(kCom[i]);
        foundPower = phy.get(kPhyPower);
        foundBias = phy.get(kBias);
        foundMask = phy.get(kPhyAuxMask);
        for (unsigned i = 0; i < 10; ++i) foundAux[i] = phy.get(kPhyAux + 4 * i);
        phyTaken = true;
        common(phyPowered);
        auxPart();
        dp_log("combo PHY %s, mode %02x -> %02x, plug %s", phyPowered ? "powered up" : "was up", foundCom[0], phy.get(kComMode), reversed ? "reversed" : "normal");
        return (phy.get(kPhyPower) & 0xff) == 0x67;
    }
    void phyBack()
    {
        if (phyTaken) {
            phy.put(kPhyPower, foundPower);
            phy.put(kPhyAuxMask, foundMask);
            for (unsigned i = 0; i < 10; ++i) phy.put(kPhyAux + 4 * i, foundAux[i]);
            phy.put(kBias, foundBias);
            phy.set(kComOverride, 3);
            phy.put(kComMode, foundCom[0]);
            phy.put(kComTypeC, foundCom[4]);
            phy.put(kComReset, foundCom[1]);
            phy.put(kComSwi, foundCom[3]);
            phy.put(kComOverride, foundCom[5]);
            phy.put(kComPower, foundCom[2]);
            phyTaken = false;
        }
        if (phyPowered) {
            gccUsb.set(kUsbResetA, 1);
            gccUsb.set(kUsbResetB, 1);
            gccAux.clear(kUsbComAux, 1);
            tcsr.clear(kReference, 1);
            gccAux.clear(kUsbAux, 1);
            if (!(foundPhyDomain & kDomainOn)) gccUsb.set(kUsbDomain, 1);
            phyPowered = false;
        }
    }

    void controllerForAux()
    {
        foundReset = ahb.get(kSwReset);
        controllerUp = true;
        ahb.put(kSwReset, foundReset | 1);
        dp_pause(1000);
        ahb.put(kSwReset, foundReset & ~1u);
        ahb.put(kAuxTimeout, 0xffff);
        ahb.put(kAuxLimits, 0xffff);
        ahb.set(kAuxControl, 1);
        ahb.put(kPhyControl, 5);
        dp_pause(1000);
        ahb.put(kPhyControl, 0);
        if ((phy.get(kComMode) & 2) == 0) common(phyPowered);        // the pulse may take the PHY's setting along
        auxPart();
    }
    // The controller's reset once more, now with the link clock running: the link part's state machines take the reset only with their clock
    // (MiaM1ku 0a96f51, after the tablet's own driver), and without it a link trained after a picture did not recover its clock there. What the
    // reset takes along, the AUX channel's settings, is set again. Only after a picture: the first plug goes as before.
    void resetLinkPart()
    {
        if (!linkBlockRuns()) return;
        next("controller reset under the link clock");
        ahb.put(kSwReset, foundReset | 1);
        dp_pause(1000);
        ahb.put(kSwReset, foundReset & ~1u);
        ahb.put(kAuxTimeout, 0xffff);
        ahb.put(kAuxLimits, 0xffff);
        ahb.set(kAuxControl, 1);
        streamed = false;
    }

    // ---- AUX channel -------------------------------------------------------------------------------------------------------------------

    void clearAuxError()
    {
        (void)ahb.get(kAuxPhyStatus);
        ahb.put(kAuxPhyClear, 0x1f);
        ahb.put(kAuxPhyClear, 0x9f);
        ahb.put(kAuxPhyClear, 0);
    }
    void acknowledge(uint32_t seen) {ahb.put(kInterrupts, (seen & kEverySignal) << 1 | (seen & (kEverySignal << 2)));}     // enables as found

    int transfer(bool native, bool read, uint32_t address, uint8_t *data, unsigned bytes, bool &again)
    {
        again = false;
        uint32_t seen = ahb.get(kInterrupts);
        if (seen & kEverySignal) acknowledge(seen);
        const uint8_t head[4] = {uint8_t(((address >> 16) & 0xf) | (read ? 0x10 : 0)), uint8_t(address >> 8), uint8_t(address), uint8_t(bytes - 1)};
        for (unsigned i = 0; i < 4 + (read ? 0 : bytes); ++i) ahb.put(kAuxData, uint32_t(i < 4 ? head[i] : data[i - 4]) << 8 | (i ? 0 : 0x80000000u));
        ahb.put(kAuxTransfer, 0);
        clearAuxError();
        ahb.put(kAuxTransfer, 0x200u | (native ? 0 : 0x500u | (read ? 0 : 0x800u)));
        unsigned waited = 0;
        while (!((seen = ahb.get(kInterrupts)) & kEverySignal) && waited < 25000) ++waited, dp_pause(10);
        if (!(seen & kEverySignal)) {                               // not even a timeout: the block itself does not run
            again = true;
            return kNoAnswer;
        }
        acknowledge(seen);
        seen &= kEverySignal;
        if (seen & 1u << 27) clearAuxError();
        if (seen & ~(1u << 3)) {
            again = seen & (1u << 9 | 1u << 12 | 1u << 21 | 1u << 27);
            return seen & (1u << 12 | 1u << 18 | 1u << 21) ? kRefusedByMonitor : kNoAnswer;
        }
        if (!read) return kFine;
        ahb.clear(kAuxTransfer, 0x200);
        ahb.put(kAuxData, 0x80000001u);
        (void)ahb.get(kAuxData);                                    // the reply's kind
        for (unsigned i = 0; i < bytes; ++i) {
            const uint32_t value = ahb.get(kAuxData);
            data[i] = uint8_t(value >> 8);
            if (((value >> 16) & 0xff) != i) return kShort;
        }
        return kFine;
    }
    int aux(bool native, bool read, uint32_t address, uint8_t *data, unsigned bytes, unsigned tries = 8)
    {
        int rc = kNoAnswer;
        for (unsigned i = 0; i < tries; ++i) {
            if (left()) return kGone;
            bool again = false;
            rc = transfer(native, read, address, data, bytes, again);
            if (!rc || !again) return rc;
            ++auxFailures;
            dp_pause(rc == kNoAnswer ? 500 : 2000);
        }
        return rc;
    }
    int readDpcd(uint32_t at, uint8_t *data, unsigned bytes, unsigned tries = 8) {return aux(true, true, at, data, bytes, tries);}
    int writeDpcd(uint32_t at, uint8_t value) {return aux(true, false, at, &value, 1);}

    // ---- the monitor ---------------------------------------------------------------------------------------------------------------------

    bool capabilities()
    {
        uint8_t probe = 0;
        (void)readDpcd(0x102, &probe, 1, 32);                       // wakes the monitor; its answer does not matter
        int rc = readDpcd(0, dpcd, 16, 32);
        if (rc) {
            dp_log("AUX: no capabilities (%d; %u tries failed, signals %08x, PHY %08x)", rc, auxFailures, ahb.get(kInterrupts), ahb.get(kAuxPhyStatus));
            return false;
        }
        uint8_t extended[16];
        if ((dpcd[14] & 0x80) && !readDpcd(0x2200, extended, 16) && extended[1] >= dpcd[1]) memcpy(dpcd, extended, 16);
        branch = dpcd[5] & 1;
        tmdsKhz = 0;
        uint8_t port[4] = {};
        if (branch && (dpcd[5] & 0x10) && !readDpcd(0x80, port, 4) && ((port[0] & 7) == 2 || (port[0] & 7) == 3)) tmdsKhz = port[1] * 2500u;
        uint8_t power = 0;                                          // awake (D0), the other bits of the register as they are (DP 1.4, 5.2.5)
        if (readDpcd(0x600, &power, 1, 3)) power = 0;
        (void)writeDpcd(0x600, uint8_t((power & ~7u) | 1));
        dp_pause(2000);
        dp_log("AUX: works. DPCD %u.%u, %02x x%u, %s%s, training interval %02x, patterns %s%s%s", dpcd[0] >> 4, dpcd[0] & 15, dpcd[1], dpcd[2] & 0x1f,
               branch ? "adapter" : "monitor", dpcd[2] & 0x80 ? ", enhanced frames" : "", dpcd[14] & 0x7f, dpcd[3] & 0x80 ? "4" : "", dpcd[2] & 0x40 ? "3" : "", "2");
        if (branch) dp_log("adapter: port type %u, most TMDS clock %u kHz%s", port[0] & 7, tmdsKhz, tmdsKhz ? "" : " (not stated)");
        return dpcd[1] >= 0x06 && (dpcd[2] & 0x1f) != 0;
    }
    // How many monitors: 0 with an adapter that has none attached. -1: no answer.
    int sinks()
    {
        uint8_t count = 0;
        if (readDpcd(0x200, &count, 1)) return -1;
        return (count & 0x3f) | ((count >> 1) & 0x40);
    }
    int edidBlock(unsigned block, uint8_t *to)
    {
        if (block >= 2) {
            uint8_t segment = uint8_t(block / 2);
            if (int rc = aux(false, false, 0x30, &segment, 1)) return rc;
        }
        uint8_t offset = block & 1 ? 128 : 0;
        if (int rc = aux(false, false, 0x50, &offset, 1)) return rc;
        for (unsigned at = 0; at < 128; at += 16)
            if (int rc = aux(false, true, 0x50, to + at, 16)) return rc;
        return edidBlockSums(to) ? kFine : kShort;
    }
    bool readEdidBlocks()
    {
        edidBytes = 0;
        int rc = kNoAnswer;
        for (unsigned tries = 0; tries < 4 && !edidBytes && rc != kGone; ++tries) {
            rc = edidBlock(0, edid);
            if (!rc && !memcmp(edid, kEdidHeader, 8)) edidBytes = 128;
            else dp_pause(50000);
        }
        if (!edidBytes) {
            dp_log("EDID: not readable (%d)", rc);
            return false;
        }
        const unsigned blocks = edid[126] < 3 ? edid[126] : 3;
        for (unsigned b = 1; b <= blocks; ++b) {
            for (unsigned tries = 0; tries < 2; ++tries)
                if (!(rc = edidBlock(b, edid + b * 128))) break;
            if (rc) break;
            edidBytes += 128;
        }
        if (edidBytes < 128u * (1 + edid[126])) dp_log("EDID: %u of %u extensions read", edidBytes / 128 - 1, edid[126]);
        return rc != kGone;
    }

    // ---- the PHY at full speed -----------------------------------------------------------------------------------------------------------

    void levels()
    {
        const unsigned fast = rate >= 2;
        const uint8_t swing = kSwing[fast][voltage][emphasis], pre = kEmphasis[fast][voltage][emphasis];
        if (swing == 0xff || pre == 0xff) return;
        for (uint32_t tx : kBothTx) {
            found.put(phy, tx + kTxDrive, swing | 0x20);
            found.put(phy, tx + kTxEmphasis, pre | 0x20);
        }
    }
    bool phyFull()
    {
        for (const Setting &s : kSerdesAll) found.put(phy, kSerdes + s.at, s.value);
        for (unsigned i = 0; i < 9; ++i) found.put(phy, kSerdes + kSerdesRateAt[i], kSerdesRate[rate][i]);
        for (uint32_t tx : kBothTx)
            for (const Setting &s : kTransmit) found.put(phy, tx + s.at, s.value);
        voltage = emphasis = 0;
        levels();
        const bool all = lanes == 4;
        found.put(phy, kPhyConfig1, 0x0f);
        phy.put(kPhyPower, 0x65u | (all || reversed ? 8 : 0) | (all || !reversed ? 0x10 : 0));
        found.put(phy, kPhyMode, reversed ? 0x4c : 0x5c);
        phy.put(kPhyAux + 4, 0x13);
        phy.put(kPhyAux + 8, 0xa4);
        found.put(phy, kPhyLane01, 5);
        found.put(phy, kPhyLane23, 5);
        found.put(phy, kPhyDivider, kPhyDivide[rate]);
        for (uint8_t step : kSteps) found.put(phy, kPhyConfig, step);
        found.put(phy, kResetSm, 0x20);
        bool ok = phy.wait(kClockReady, 1, 1, 10000, 500);
        ok = phy.wait(kCmnStatus, 3, 3, 10000, 500) && ok;
        phy.put(kPhyConfig, 0x19);
        ok = phy.wait(kPhyStatus, 3, 3, 10000, 500) && ok;
        const uint32_t two = lanes == 2 ? 0x3f : 0x3e, biasA = all ? 0x3f : reversed ? two : 0x15, biasB = all ? 0x3f : reversed ? 0x15 : two;
        found.put(phy, kTxA + kTxHighZ, lanes == 1 && reversed ? 0x13 : 0x10);
        found.put(phy, kTxA + kTxBias, biasA);
        found.put(phy, kTxB + kTxHighZ, lanes == 1 && !reversed ? 0x13 : 0x10);
        found.put(phy, kTxB + kTxBias, biasB);
        phy.put(kPhyConfig, 0x18);
        dp_pause(2000);
        phy.put(kPhyConfig, 0x19);
        ok = phy.wait(kPhyStatus, 2, 2, 10000, 500) && ok;
        for (uint32_t tx : kBothTx) {
            found.put(phy, tx + kTxPolarity, 0x0a);
            phy.put(tx + kTxDrive, 0x27);
            phy.put(tx + kTxEmphasis, 0x20);
        }
        if (!ok) dp_log("PHY: %s: its PLL does not lock (ready %02x, common %02x, status %02x)", kRateName[rate], phy.get(kClockReady), phy.get(kCmnStatus), phy.get(kPhyStatus));
        return ok;
    }

    bool linkClocksOn()
    {
        linkClocks = true;
        found.put(cc, kCcLinkRoot + 4, (cc.get(kCcLinkRoot + 4) & ~0x371fu) | 1u << 8 | 1);
        (void)rootUpdate(kCcLinkRoot);                              // may stay pending until a branch runs
        const bool a = branchOn(kCcLink), b = branchOn(kCcLinkIntf);
        if (a && b && cc.wait(kCcLinkRoot, 1, 0, 1000, 5)) return true;
        dp_log("the link clock does not run: root %08x %08x, branches %08x %08x", cc.get(kCcLinkRoot), cc.get(kCcLinkRoot + 4), cc.get(kCcLink), cc.get(kCcLinkIntf));
        return false;
    }
    bool linkBlockRuns() {return linkClocks && runs(cc.get(kCcLink)) && runs(cc.get(kCcLinkIntf));}
    bool pixelBlockRuns() {return pixelClock && linkBlockRuns() && runs(cc.get(kCcPixel));}
    void linkClocksOff()
    {
        branchOff(kCcLinkIntf);
        branchOff(kCcLink);
    }

    // ---- training -----------------------------------------------------------------------------------------------------------------------

    void mainLinkOn()
    {
        mainLink = true;
        const uint32_t v = link.get(kMainLink) & ~3u;
        found.put(link, kMainLink, v);
        link.put(kMainLink, v | 2);
        link.put(kMainLink, v);
        link.put(kMainLink, v | 1 | 1u << 25);
        found.put(link, kConfig, 2u << 13 | (lanes - 1) << 4 | 0x107u | (dpcd[2] & 0x80 ? 0x40 : 0) | (dpcd[13] & 1 ? 0x400 : 0));
        found.put(link, kLaneMap, 0xe4);
    }
    bool pattern(unsigned which)                                    // training pattern 1 to 4
    {
        found.put(link, kState, 0);
        link.put(kState, 1u << (which - 1));
        if (link.wait(kReadyBits, 1u << (which + 2), 1u << (which + 2), 10000, 1000)) return true;
        dp_log("training: the controller does not send pattern %u (%08x)", which, link.get(kReadyBits));
        return false;
    }
    static bool recovered(const uint8_t *s, unsigned count)
    {
        for (unsigned i = 0; i < count; ++i)
            if (!(s[i / 2] >> (4 * (i & 1)) & 1)) return false;
        return true;
    }
    static bool equalized(const uint8_t *s, unsigned count)
    {
        for (unsigned i = 0; i < count; ++i)
            if ((s[i / 2] >> (4 * (i & 1)) & 7) != 7) return false;
        return s[2] & 1;
    }
    int sendLevels()
    {
        levels();
        uint8_t each[4];
        for (uint8_t &e : each) e = uint8_t(voltage | emphasis << 3 | (voltage >= 3 ? 4 : 0) | (emphasis >= 3 ? 0x20 : 0));
        return aux(true, false, 0x103, each, lanes);
    }
    void asked(const uint8_t *s)                                    // the highest wish of all lanes
    {
        voltage = emphasis = 0;
        for (unsigned i = 0; i < lanes; ++i) {
            const uint8_t a = s[4 + i / 2] >> (4 * (i & 1)) & 0xf;
            if ((a & 3) > voltage) voltage = a & 3;
            if ((a >> 2) > emphasis) emphasis = a >> 2;
        }
        if (emphasis > 3 - voltage) emphasis = uint8_t(3 - voltage);
    }
    void tell(const char *phase, unsigned round, const uint8_t *s)
    {
        dp_log("training %s %u: level %u/%u, lanes 0-3: %x %x %x %x, aligned %u, wishes %02x %02x", phase, round, voltage, emphasis, s[0] & 15, s[0] >> 4, s[1] & 15,
               s[1] >> 4, s[2] & 1, s[4], s[5]);
    }

    unsigned which = 0, patternLimit = 4;                           // the equalizer's training pattern: used last, highest allowed
    enum Trained {kTrained, kClockFailed, kEqualizeFailed, kStopped};
    Trained trainOnce(uint8_t *s)
    {
        const uint32_t stated = dpcd[14] & 0x7f, interval = stated > 4 ? 4 : stated, clockUs = interval && dpcd[0] < 0x14 ? interval * 4000 : 100, equalizeUs = interval ? interval * 4000 : 400;
        if (!pattern(1)) return kClockFailed;
        int rc = writeDpcd(0x102, 0x21);
        voltage = emphasis = 0;
        if (!rc) rc = sendLevels();
        unsigned round = 0;
        for (unsigned same = 0; !rc; ++same) {
            if (same == 5 || round == 20) return kClockFailed;
            dp_pause(clockUs);
            if ((rc = readDpcd(0x202, s, 6))) break;
            tell("clock", ++round, s);
            if (recovered(s, lanes)) break;
            if (voltage >= 3) return kClockFailed;
            const uint8_t was = voltage;
            asked(s);
            if (voltage != was) same = 0;
            rc = sendLevels();
        }
        which = dpcd[3] & 0x80 && patternLimit >= 4 ? 4 : dpcd[2] & 0x40 && patternLimit >= 3 ? 3 : 2;
        if (!rc && !pattern(which)) return kEqualizeFailed;
        if (!rc) rc = writeDpcd(0x102, which == 4 ? 0x07 : which == 3 ? 0x23 : 0x22);
        for (round = 1; !rc && round <= 6; ++round) {
            dp_pause(equalizeUs < 1000 ? 1000 : equalizeUs);
            if ((rc = readDpcd(0x202, s, 6))) break;
            tell("equalizer", round, s);
            if (!recovered(s, lanes)) return kClockFailed;
            if (equalized(s, lanes)) return kTrained;
            asked(s);
            rc = sendLevels();
        }
        return rc == kGone ? kStopped : kEqualizeFailed;
    }

    unsigned bestRate() const
    {
        unsigned best = 0;
        for (unsigned r = 0; r < kRates; ++r)
            if (dpcd[1] >= kBandwidthCode[r] && r < rateLimit) best = r;
        return best;
    }
    unsigned mostLanes() const
    {
        const unsigned offered = dpcd[2] & 0x1f, fit = offered < pinLanes ? offered : pinLanes;
        return fit >= 4 ? 4 : fit >= 2 ? 2 : 1;
    }

    // The transmitters' drivers, bias and polarity and the two state machines as after power-on, before the PHY's power goes: the next plug or
    // attempt then starts from the same state as the first (MiaM1ku 0a96f51; the tablet's own driver does the same before power-down). Through
    // the journal: what was found comes back with the rest when the PHY is given back.
    void park()
    {
        for (uint32_t tx : kBothTx) {
            found.put(phy, tx + kTxHighZ, 0);
            found.put(phy, tx + kTxBias, 0);
            found.put(phy, tx + kTxPolarity, 0);
        }
        found.put(phy, kPhyConfig, 0);
        found.put(phy, kResetSm, 0);
    }
    void lower()                                                    // between two attempts
    {
        if (linkBlockRuns()) {
            link.put(kState, 0);
            link.clear(kMainLink, 1);
        }
        rootBack(kCcLinkRoot, kCcLink);                             // the root off the PLL before the PLL stops
        linkClocksOff();
        park();
        phy.put(kPhyPower, 2);
        dp_pause(20000);
    }

    // PHY, clocks and training from the fastest link both sides know, slower or on fewer lanes when that does not work.
    bool train()
    {
        rate = bestRate();
        lanes = mostLanes();
        const unsigned top = rate;
        sinkTouched = true;
        patternLimit = 4;
        for (unsigned attempt = 1; attempt <= 14; ++attempt) {
            if (attempt > 1) lower();
            if (left()) return false;
            dp_log("training: attempt %u, %s on %u lane%s", attempt, kRateName[rate], lanes, lanes > 1 ? "s" : "");
            uint8_t s[6] = {};
            which = 0;
            Trained result = kEqualizeFailed;
            if (phyFull() && linkClocksOn()) {
                if (streamed) resetLinkPart();
                mainLinkOn();
                uint8_t spread[2] = {uint8_t(dpcd[3] & 1 ? 0x10 : 0), 1};
                if (writeDpcd(0x101, uint8_t(lanes | (dpcd[2] & 0x80))) || writeDpcd(0x100, kBandwidthCode[rate]) || aux(true, false, 0x107, spread, 2)) {
                    dp_log("training: the monitor does not take the link's settings");
                    result = left() ? kStopped : kEqualizeFailed;
                } else {
                    if (dpcd[13] & 1) (void)writeDpcd(0x10a, 1);
                    result = trainOnce(s);
                }
                link.put(kState, 0);
            } else if (!runs(cc.get(kCcLink))) result = kClockFailed;
            if (result == kTrained) {
                dp_log("training: done, %s on %u lanes, level %u/%u", kRateName[rate], lanes, voltage, emphasis);
                (void)writeDpcd(0x102, 0);
                return true;
            }
            if (result == kStopped || left()) return false;
            dp_log("training: attempt %u failed (%s)", attempt, result == kClockFailed ? "clock recovery" : "equalizer");
            (void)writeDpcd(0x102, 0);
            if (result == kEqualizeFailed && which > 2) patternLimit = which - 1;      // the same link with the simpler pattern first (Lenovo's driver, MiaM1ku)
            else if (rate) --rate;
            else if (lanes > 1) lanes /= 2, rate = top;
            else break;
        }
        return false;
    }
    // Still in step? Asked when the monitor pulses its line.
    bool holds()
    {
        uint8_t s[6] = {};
        if (readDpcd(0x200, s, 6)) return false;
        if (s[1]) (void)writeDpcd(0x201, s[1]);
        return equalized(s + 2, lanes);
    }

    // ---- the picture ---------------------------------------------------------------------------------------------------------------------

    // m / n next to num / den with both below 65536
    static void ratio16(uint32_t num, uint32_t den, uint32_t &m, uint32_t &n)
    {
        uint32_t a = num, b = den;
        while (b) {
            const uint32_t r = a % b;
            a = b;
            b = r;
        }
        m = num / a, n = den / a;
        if (m <= 0xffff && n <= 0xffff) return;
        uint64_t error = ~0ull, errorN = 1;
        for (uint64_t q = 1; q <= 0xffff; ++q) {
            const uint64_t p = (q * num + den / 2) / den, e = p * den > q * num ? p * den - q * num : q * num - p * den;
            if (p && p <= 0xffff && e * errorN < error * q) error = e, errorN = q, m = uint32_t(p), n = uint32_t(q);
        }
    }
    bool pixelClockOn(uint32_t khz)
    {
        uint32_t m, n;
        ratio16(khz, kPixelSourceKhz[rate], m, n);
        const uint32_t d = n < m ? m : n > 2 * (n - m) ? 2 * (n - m) : n;
        pixelClock = true;
        if (m != n) {
            found.put(cc, kCcPixelRoot + 8, m);
            found.put(cc, kCcPixelRoot + 0xc, ~(n - m) & 0xffff);
            found.put(cc, kCcPixelRoot + 0x10, ~d & 0xffff);
        }
        found.put(cc, kCcPixelRoot + 4, (cc.get(kCcPixelRoot + 4) & ~0x3700u) | 2u << 8 | (m != n ? 0x2000 : 0));
        (void)rootUpdate(kCcPixelRoot);
        const bool on = branchOn(kCcPixel);
        if (on && cc.wait(kCcPixelRoot, 1, 0, 1000, 5)) {
            dp_log("pixel clock %u kHz (%u / %u of %u kHz)", khz, m, n, kPixelSourceKhz[rate]);
            return true;
        }
        dp_log("the pixel clock does not run: root %08x %08x, branch %08x", cc.get(kCcPixelRoot), cc.get(kCcPixelRoot + 4), cc.get(kCcPixel));
        return false;
    }
    bool signal(uint32_t bit, uint32_t ms)
    {
        for (uint32_t t = 0; t <= ms; ++t) {
            const uint32_t v = ahb.get(kInterrupts2);
            if (v & bit) {
                ahb.put(kInterrupts2, bit << 1 | (v & (0x249u << 2)));
                return true;
            }
            dp_pause(1000);
        }
        return false;
    }

    // The timing on the link. With one pixel a clock the controller's own test pattern fills the picture until handOver().
    bool startStream(const Mode &m)
    {
        wide = wideBus(m);
        const uint32_t khz = wide ? m.khz / 2 : m.khz;
        if (!pixelClockOn(khz)) return false;
        streaming = true;
        const uint32_t htot = m.htot(), vtot = m.vtot(), hstart = uint32_t(m.hsw) + m.hbp, vstart = uint32_t(m.vsw) + m.vbp;
        uint32_t mv, nv;
        ratio16(khz, kPixelSourceKhz[rate], mv, nv);                 // the clock as it really is, halved or not
        mv *= wide ? 10 : 5;
        if (nv < 0x8000) {
            const uint32_t times = 0x8000 / nv;
            mv *= times, nv *= times;
        }
        nv *= rate == 3 ? 3 : rate == 2 ? 2 : 1;
        found.put(link, kMainLink, link.get(kMainLink) | 3u << 23);
        found.put(link, kMisc, (link.get(kMisc) & ~0xe0u) | 0x21);
        found.put(link, kTotal, vtot << 16 | htot);
        found.put(link, kStart, vstart << 16 | hstart);
        found.put(link, kSync, uint32_t(m.vneg) << 31 | uint32_t(m.vsw) << 16 | uint32_t(m.hneg) << 15 | m.hsw);
        found.put(link, kActive, uint32_t(m.h) << 16 | m.w);
        found.change(pixel, kBusWidth, 0x10, wide ? 0x10 : 0);
        found.put(link, kMvid, mv);
        found.put(link, kNvid, nv);
        found.put(pixel, kDither, 0);
        const TransferUnit unit = transferUnit(m, rate, lanes);
        found.put(link, kBoundary, unit.boundary);
        found.put(link, kUnit, unit.tu);
        found.put(link, kBoundary2, unit.boundary2);
        if (!wide) {
            found.put(pixel, 0x18, htot << 16 | m.hsw);
            found.put(pixel, 0x1c, vtot * htot);
            found.put(pixel, 0x24, m.vsw * htot);
            found.put(pixel, 0x4c, (hstart + m.w - 1) << 16 | hstart);
            found.put(pixel, 0x2c, vstart * htot + hstart);
            found.put(pixel, 0x34, (vtot - m.vfp) * htot - 1 - m.hfp);
            for (uint8_t at : kZeroes) found.put(pixel, at, 0);
            found.put(pixel, kPattern, 0x100);                      // squares
            found.put(pixel, kPatternConfig, 5);
            found.put(pixel, kBist, 1);
            found.put(pixel, kTimingOn, 1);
        }
        found.put(link, kState, 0x80);                              // send video
        streamed = true;
        const bool ready = signal(1, 200), sends = link.wait(kReadyBits, 1, 1, 10000, 1000);
        dp_log("picture on the link: %ux%u, unit %u, boundary %08x %08x, M %x N %x, %u pixel%s a clock: ready %u, sends %u", m.w, m.h, unit.tu, unit.boundary,
               unit.boundary2, mv, nv, wide ? 2 : 1, wide ? "s" : "", ready, sends);
        return true;
    }
    void handOver()                                                 // the display controller's pixels instead of the test pattern
    {
        if (wide || !pixelBlockRuns()) return;
        pixel.put(kPattern, 0);
        pixel.put(kBist, 0);
        pixel.put(kTimingOn, 0);
        link.put(kState, 0x80);
        (void)signal(1, 100);
    }
    void idle()                                                     // before the display controller stops
    {
        if (!streaming || !linkBlockRuns()) return;
        link.put(kState, 0x100);
        streamed = true;
        (void)signal(8, 30);
    }
    void stopStream()
    {
        if (!streaming) return;
        streaming = false;
        if (pixelBlockRuns()) {
            pixel.put(kBist, 0);
            pixel.put(kTimingOn, 0);
            pixel.put(kPattern, 0);
            link.put(kState, 0);
        }
        pixelOff();
    }
    void pixelOff()
    {
        if (!pixelClock) return;
        const bool alive = pixelBlockRuns();
        (void)found.undo(pixel, alive);
        rootBack(kCcPixelRoot, kCcPixel);
        branchOff(kCcPixel);
        pixelClock = false;
    }

    // ---- up and down as a whole ---------------------------------------------------------------------------------------------------------

    bool wake(bool turned, unsigned lanesOfPins)
    {
        reversed = turned;
        pinLanes = lanesOfPins;
        auxFailures = 0;
        next("DisplayPort AUX clock");
        if (!auxClock()) return false;
        next("combo PHY for AUX");
        if (!phyForAux()) return false;
        next("side-band switch");
        if (!sideband.toDisplay(reversed)) return false;
        next("DisplayPort controller reset");
        controllerForAux();
        return true;
    }
    // Leaves AUX alone: for another attempt with the same monitor.
    void linkDown()
    {
        idle();
        stopStream();
        if (sinkTouched && !left()) (void)writeDpcd(0x102, 0);
        sinkTouched = false;
        if (mainLink && linkBlockRuns()) {
            link.put(kState, 0);
            link.clear(kMainLink, 1);
        }
        (void)found.undo(link, linkBlockRuns());
        mainLink = false;
        if (linkClocks) {
            rootBack(kCcLinkRoot, kCcLink);
            linkClocksOff();
            linkClocks = false;
        }
        if (phyTaken && phyAwake()) {
            park();
            phy.put(kPhyPower, 2);
            (void)found.undo(phy, true);
            auxPart();
        } else (void)found.undo(phy, false);
    }
    void down()
    {
        linkDown();
        if (controllerUp && runs(cc.get(kCcAux))) {
            ahb.clear(kAuxControl, 1);
            ahb.put(kSwReset, foundReset | 1);
            dp_pause(1000);
            ahb.put(kSwReset, foundReset & ~1u);
        }
        controllerUp = false;
        sideband.back();
        phyBack();
        if (auxClockOn) {
            branchOff(kCcAux);
            rootBack(kCcAuxRoot, kCcAux);
            auxClockOn = false;
        }
    }
};

}  // namespace

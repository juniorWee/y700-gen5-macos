// SPDX-License-Identifier: BSD-2-Clause-Patent
// The two transmitters of the panel's links (the DSI PHYs, 3 nm, version 7.2) and the clock generator in them, off while nobody sends. On, they are rated 98 mA at
// 0.88 V, off 0.1 (this tablet's device tree, qcom,supply-enable-load and -disable-load), and the tree says that this panel allows it: qcom,panel-allow-phy-poweroff.
// Android has them off in the dark.
//
// Order: Linux drivers/gpu/drm/msm/dsi/phy/dsi_phy_7nm.c, dsi_pll_7nm_vco_unprepare and dsi_7nm_phy_disable, backwards dsi_7nm_phy_enable, dsi_pll_7nm_vco_prepare;
// registers: Linux registers/display/dsi_phy_7nm.xml. The values are the ones found: what the boot loader worked out for this panel. All are written again,
// because nobody promises that they survive. Compared with MiaM1ku's DpuCold.h, which does the same for the SM8750.
//
// Only while the links' own clocks stand still. The registers need nothing but the bus clock of the display, which always runs. Io, further to PanelSleep.h:
//   uint32_t phy(side, at), void phy(side, at, value): from the transmitter's own beginning; its clock generator's registers begin at kPll
#pragma once
#include <stdint.h>

namespace baldur_panel {

template <class Io> class Senders {
public:
    explicit Senders(Io &with) : io(with) {}
    bool isOff = false;

    // As they are, while both work: read once, before the first time off.
    bool remember()
    {
        if (known) return true;
        for (uint32_t side = 0; side < 2; ++side) {
            const uint32_t blocks = io.phy(side, kBlocks);
            if (blocks == ~0u || (blocks & kPowered) != kPowered || !(io.phy(side, kStatus) & 1)) return false;     // the generator's registers need that power, too
        }
        started = (io.phy(0, kStart) & 1) | (io.phy(1, kStart) & 1) << 1;                           // one drives both sides here
        for (uint32_t side = 0; side < 2; ++side)
            if (started & 1u << side && !(io.phy(side, kLocked) & 1)) return false;
        if (!started) return false;
        for (uint32_t side = 0; side < 2; ++side) each([&](uint32_t i, uint32_t at) { found[side][i] = io.phy(side, at); });
        return known = true;
    }

    // false: they stay on, that costs power and no more.
    bool off()
    {
        if (isOff) return true;
        if (!remember()) return failed = "the transmitters are not as expected", false;
        cut();
        return isOff = true;
    }

    // true: as they were before. false: off again, to be asked once more; failed says why.
    bool on()
    {
        if (!isOff) return true;
        for (uint32_t side = 0; side < 2; ++side) {
            io.phy(side, kReference, 1);
            io.us(500);
            if (!comes(side, kStatus, 5, 200)) return giveUp("the reference of a transmitter");
            io.phy(side, kBlocks, kPowered);
            io.phy(side, kStart, 0);
            io.phy(side, kFifo, 0);
            write(side, 0, kBeforeCount);
            io.phy(side, kBlocks, value(side, kBlocks));
            write(side, kBeforeCount, kOwnCount);
        }
        for (uint32_t side = 0; side < 2; ++side) {
            io.phy(side, kBias, value(side, kBias));
            io.us(1);
            write(side, kOwnCount, kCount);
        }
        for (uint32_t side = 0; side < 2; ++side) {
            if (!(started & 1u << side)) continue;
            io.phy(side, kStart, 1);
            if (!comes(side, kLocked, 100, 50)) return giveUp("the clock generator of the links");
        }
        for (uint32_t side = 0; side < 2; ++side) {                                                 // the digital half begins anew, before it is given the clock
            io.phy(side, kBeginAnew, 1);
            io.phy(side, kBeginAnew, 0);
        }
        for (uint32_t side = 0; side < 2; ++side) io.phy(side, kOutput, value(side, kOutput));
        for (uint32_t side = 0; side < 2; ++side) io.phy(side, kFifo, 1);
        isOff = false;
        return true;
    }

    // Once the links' clocks run again, before the hosts are reset (the vendor's dsi_phy_toggle_resync_fifo).
    void align()
    {
        for (uint32_t side = 0; side < 2; ++side) io.phy(side, kFifo, 0), io.phy(side, kFifo, 1);
    }

    const char *failed = nullptr;

private:
    static constexpr uint32_t kPll = 0x500, kLane = 0x200, kLaneStep = 0x80;
    static constexpr uint32_t kDivider = 0x10, kOutput = 0x14, kFifo = 0x1c, kBlocks = 0x24, kStart = 0x3c, kLanesOn = 0xa0, kBeginAnew = 0x128, kStatus = 0x140,
                              kReference = 0x1ac, kLane0Listens = kLane + 0x14, kBias = kPll + 0x28, kLocked = kPll + 0x1b0;
    static constexpr uint32_t kOutputOn = 1u << 5;                                                  // kOutput
    static constexpr uint32_t kLanes = 0x1f, kGenerator = 1u << 5, kPowered = 1u << 6 | kGenerator; // kBlocks
    // Written before all blocks are powered, after it, and to the clock generator; in Linux's order. The lanes' come behind the second list.
    static constexpr uint16_t kBefore[] = {0x114, 0x34, 0x38, 0x18, 0x20, 0x110, 0x30, 0x10c, 0xec, 0xf0, 0x104, 0x108, 0xf4, 0xf8, 0xfc, 0x100};
    static constexpr uint16_t kAfter[] = {0xa0, 0xa4, 0xa8, 0xac, 0xb0, 0x28, 0x2c, 0x1b0, 0x40, 0xb4, 0xb8, 0xbc, 0xc0, 0xc4, 0xc8, 0xcc, 0xd0, 0xd4, 0xd8, 0xdc, 0xe0,
                                          0xe4, 0xe8, kDivider};
    static constexpr uint16_t kRate[] = {0xbc, 0xe0, 0xe4, 0xe8, 0xec, 0x158, 0x194, 0x250, 0x248, 0x258, 0x240, 0x18, 0x04, 0x10, 0x20, 0x24, 0x44, 0x68, 0x78, 0xa8, 0xb8,
                                         0xc8, 0x160, 0x168, 0x170, 0x178, 0x190, 0x90, 0x94, 0x260, 0x104, 0x108, 0x10c, 0x110, 0x114, 0x118, 0x120, 0x124, 0x128, 0x12c, 0x130,
                                         0x134, 0x150, 0x154};
    static constexpr uint16_t kApart[] = {kBlocks, kBias, kOutput};                                 // not written with a list
    static constexpr uint32_t kLaneCount = 5, kLaneWords = 7, kBeforeCount = sizeof kBefore / 2, kAfterCount = sizeof kAfter / 2,
                              kOwnCount = kBeforeCount + kAfterCount + kLaneCount * kLaneWords, kCount = kOwnCount + sizeof kRate / 2, kAll = kCount + sizeof kApart / 2;

    static constexpr uint32_t place(uint32_t i)
    {
        if (i < kBeforeCount) return kBefore[i];
        if ((i -= kBeforeCount) < kAfterCount) return kAfter[i];
        if ((i -= kAfterCount) < kLaneCount * kLaneWords) return kLane + kLaneStep * (i / kLaneWords) + 4 * (i % kLaneWords);
        if ((i -= kLaneCount * kLaneWords) < sizeof kRate / 2) return kPll + kRate[i];
        return kApart[i - sizeof kRate / 2];
    }
    template <class Do> static void each(Do what) { for (uint32_t i = 0; i < kAll; ++i) what(i, place(i)); }
    uint32_t value(uint32_t side, uint32_t at) const
    {
        for (uint32_t i = kCount; i < kAll; ++i)
            if (place(i) == at) return found[side][i];
        return 0;
    }
    void write(uint32_t side, uint32_t from, uint32_t to) { for (uint32_t i = from; i < to; ++i) io.phy(side, place(i), found[side][i]); }
    bool comes(uint32_t side, uint32_t at, uint32_t us, uint32_t tries)
    {
        for (uint32_t i = 0; i < tries; ++i) {
            if (io.phy(side, at) & 1) return true;
            io.us(us);
        }
        return false;
    }
    void cut()
    {
        for (uint32_t side = 0; side < 2; ++side) {
            io.phy(side, kOutput, io.phy(side, kOutput) & ~kOutputOn);                              // the clock's way out first, so that no half cycle gets out
            if (started & 1u << side) io.phy(side, kStart, 0);
            io.phy(side, kFifo, 0);
            const uint32_t blocks = io.phy(side, kBlocks);
            if ((blocks & kPowered) == kPowered) io.phy(side, kBias, 0);                            // the generator's registers are there only behind both bits
            io.phy(side, kBlocks, blocks & ~kGenerator);
            io.us(1);
        }
        for (uint32_t side = 2; side-- > 0;) {
            io.phy(side, kLane0Listens, 0);
            io.phy(side, kReference, 0);
            io.us(2);
            io.phy(side, kBlocks, io.phy(side, kBlocks) & ~kLanes);
            io.phy(side, kLanesOn, 0);
            io.phy(side, kBlocks, 0);
        }
    }
    bool giveUp(const char *what)
    {
        failed = what;
        cut();
        return false;
    }

    Io &io;
    uint32_t found[2][kAll] = {};
    uint32_t started = 0;
    bool known = false;
};

}  // namespace baldur_panel

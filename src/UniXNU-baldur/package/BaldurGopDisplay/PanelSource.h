// SPDX-License-Identifier: BSD-2-Clause-Patent
// What the display controller lives on, taken away while the panel sleeps and nobody else needs the controller: its clock and the display's bus clock go back
// to the crystal, the two generators behind them stop, and the display asks for less voltage. Android's clock list in the dark shows the same: both
// generators off, the bus at 19.2 MHz.
//
// The registers stay readable and keep their values: the crystal still runs, and the supplies stay above the lowest level that logic runs at. So nothing has
// to be written again but the sources' choice. Voltage first and the generators after it on the way up, the other way round down.
//
// Linux: clk_rcg2_shared_disable/_enable (clk-rcg2.c), alpha_pll_lucid_evo_enable/_disable (clk-alpha-pll.c, for TAYCAN_EKO_T too), dispcc-kaanapali.c.
// Io, further to PanelSleep.h: bool supply(bool lit): the level for pictures or for the dark, true once the power controller has acknowledged it;
// bool supplied(): the level for pictures is the display's own request. Without one, asking for less would not be ours to do.
#pragma once
#include <stdint.h>

namespace baldur_panel {

template <class Io> class Source {
public:
    explicit Source(Io &with) : io(with) {}
    bool isDown = false;
    const char *failed = nullptr;

    // Only while both clocks of the controller stand still. false: everything as before, that costs power and no more.
    bool down()
    {
        if (isDown) return true;
        if (!io.supplied()) return no("the display's supplies are not its own");
        if (!remember()) return no("the display's clock sources are not as expected");
        for (uint32_t i = 0; i < 2; ++i)
            if (!choose(i, 0)) {
                while (i-- > 0) (void)choose(i, chosen[i]);
                return no("a clock source does not go back to the crystal");
            }
        for (uint32_t i = 0; i < 2; ++i) if (used & 1u << i) stop(i);
        isDown = true;
        if (io.supply(false)) return true;
        (void)up();
        return no("the supplies do not go down");
    }

    // false: the clocks must not run yet. To be asked again.
    bool up()
    {
        if (!isDown) return true;
        if (!io.supply(true)) return no("the supplies do not come up");
        for (uint32_t i = 0; i < 2; ++i) if (used & 1u << i && !start(i)) return no("a generator of the display does not lock");
        for (uint32_t i = 2; i-- > 0;) if (!choose(i, chosen[i])) return no("a clock source stays at the crystal");
        isDown = false;
        return true;
    }

private:
    static constexpr uint32_t kSource[2] = {0x8164, 0x8378};                                        // the controller's and the bus's: command, then + 4 the choice
    static constexpr uint32_t kUpdate = 1, kRootOn = 1u << 1, kRootOff = 1u << 31;                  // command
    static constexpr uint32_t kGenerator[2] = {0x0000, 0x1000}, kMode = 0, kRun = 4, kOutputs = 0x18;
    static constexpr uint32_t kGoesOut = 1, kLocked = 1u << 31, kThree = 7;                         // kMode, kOutputs

    // Of a choice: the generator behind it, 2 for the crystal, 3 for anything else.
    static constexpr uint32_t behind(uint32_t choice)
    {
        switch (choice >> 8 & 7) {
        case 0: return 2;
        case 1: return 0;
        case 4: case 6: return 1;
        }
        return 3;
    }

    bool remember()
    {
        if (known) return true;
        used = 0;
        for (uint32_t i = 0; i < 2; ++i) {
            chosen[i] = io.cc(kSource[i] + 4);
            const uint32_t from = behind(chosen[i]);
            if (chosen[i] == ~0u || from > 2 || (i && !from)) return false;                         // the bus never comes from the first one
            if (from < 2) used |= 1u << from;
        }
        for (uint32_t i = 0; i < 2; ++i) {
            if (!(used & 1u << i)) continue;
            outputs[i] = io.cc(kGenerator[i] + kOutputs);
            const uint32_t mode = io.cc(kGenerator[i] + kMode);
            if (!(mode & kLocked) || !(mode & kGoesOut) || !(io.cc(kGenerator[i] + kRun) & 1)) return false;
        }
        return known = true;
    }

    bool choose(uint32_t i, uint32_t choice)
    {
        const uint32_t at = kSource[i];
        if (io.cc(at + 4) == choice) return true;
        io.cc(at, io.cc(at) | kRootOn);
        bool good = comes(at, kRootOff, 0);
        if (good) {
            const uint32_t before = io.cc(at + 4);
            io.cc(at + 4, choice);
            io.cc(at, io.cc(at) | kUpdate);
            good = comes(at, kUpdate, 0);
            if (!good) io.cc(at + 4, before);
        }
        io.cc(at, io.cc(at) & ~kRootOn);
        return good;
    }

    void stop(uint32_t i)
    {
        const uint32_t at = kGenerator[i];
        io.cc(at + kMode, io.cc(at + kMode) & ~kGoesOut);
        io.cc(at + kOutputs, io.cc(at + kOutputs) & ~kThree);
        io.cc(at + kRun, 0);
    }

    bool start(uint32_t i)
    {
        const uint32_t at = kGenerator[i];
        io.cc(at + kRun, 1);
        if (!comes(at + kMode, kLocked, kLocked)) return false;
        io.cc(at + kOutputs, outputs[i]);
        io.cc(at + kMode, io.cc(at + kMode) | kGoesOut);
        return true;
    }

    bool comes(uint32_t at, uint32_t bit, uint32_t wanted)
    {
        for (uint32_t i = 0; i < 200; ++i) {
            if ((io.cc(at) & bit) == wanted) return true;
            io.us(5);
        }
        return false;
    }
    bool no(const char *what) { failed = what; return false; }

    Io &io;
    uint32_t chosen[2] = {}, outputs[2] = {}, used = 0;
    bool known = false;
};

}  // namespace baldur_panel

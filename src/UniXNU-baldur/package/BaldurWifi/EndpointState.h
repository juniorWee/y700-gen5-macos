// SPDX-License-Identifier: BSD-2-Clause-Patent
// What the radio's chip forgets with every reset, and somebody has to tell it again: its configuration space, as pci_save_state and pci_restore_state do it in
// Linux. The radio core sets the address and the number of its messages once, when it is probed, and later only switches them on and off. After a reset the
// address is 0, and the first message is a write to there. One of two suspects for the stops of 30 December 2026 on the way back (the other: core/0009).
// BAR 0 and the command: pcieLinkUp.
#pragma once
#include <stdint.h>

namespace baldur_link {

class EndpointState {
    uint32_t pcie_ = 0, msi_ = 0, control_ = 0, control2_ = 0, flags_ = 0, words_[4] = {};
    unsigned count_ = 0;
    bool known_ = false;
    static constexpr uint32_t kControl = 0x08, kControl2 = 0x28, kEnable = 1u << 16, kWide = 1u << 23, kMaskable = 1u << 24;

public:
    bool known() const { return known_; }
    uint32_t target() const { return words_[0]; }

    // From a chip that works. pcie, msi: where the two capabilities are. Config: read(at), write(at, value), 32 bits.
    template <class Config> void save(Config &config, uint32_t pcie, uint32_t msi)
    {
        const uint32_t flags = config.read(msi);
        const unsigned count = 2 + !!(flags & kWide) + !!(flags & kMaskable);
        uint32_t words[4] = {};
        for (unsigned n = 0; n < count; ++n) words[n] = config.read(msi + 4 + 4 * n);
        if (flags == ~0u || !words[0]) return;                  // no chip, or one that has just forgotten: what was known stays
        pcie_ = pcie, msi_ = msi, flags_ = flags, count_ = count;
        for (unsigned n = 0; n < 4; ++n) words_[n] = words[n];
        control_ = config.read(pcie + kControl) & 0xffff;       // the upper halves are status bits, and a one written there clears
        control2_ = config.read(pcie + kControl2) & 0xffff;
        known_ = true;
    }
    // False: the chip may not be used, its messages would go anywhere, and they are off. Otherwise they are on or off as they were: after the reset the core may
    // have switched them on already, and it does that once.
    template <class Config> bool restore(Config &config) const
    {
        if (!known_) return false;
        const uint32_t on = config.read(msi_) & kEnable;
        config.write(msi_, flags_ & ~kEnable);
        config.write(pcie_ + kControl, control_);
        config.write(pcie_ + kControl2, control2_);
        for (unsigned n = 0; n < count_; ++n) config.write(msi_ + 4 + 4 * n, words_[n]);
        for (unsigned n = 0; n < count_; ++n) if (config.read(msi_ + 4 + 4 * n) != words_[n]) return false;
        if (on) config.write(msi_, flags_ | kEnable);
        return true;
    }
};

}  // namespace baldur_link

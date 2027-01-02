// SPDX-License-Identifier: BSD-2-Clause-Patent
// The Wi-Fi chip's PCIe link may rest between two packets: L1 (the lanes idle) and L1.2 (both ends' transmitters and the reference clock off, woken by the
// CLKREQ# line). Nothing here touches hardware (tests/link_rest.cpp); Io reads and writes a register of the ROOT port or the END point.
// The rules are those of the PCI Express specification, the numbers are worked out as in Linux's drivers/pci/pcie/aspm.c: the substates are only changed
// while L1 is not allowed; L1 is allowed at the root port first and forbidden at the end point first.
#pragma once
#include <stdint.h>

namespace baldur_link {

enum End : unsigned {Root, Point};
struct Places {uint32_t pcie, substates, latency;};             // where a capability lies in the configuration space; 0: there is none. latency: the end point's

constexpr uint32_t kLinkControl = 0x10, kDeviceControl2 = 0x28, kLinkAbilities = 0x0c, kL1 = 1u << 1, kLatencyReports = 1u << 10;
constexpr uint32_t kAbilities = 4, kControl1 = 8, kControl2 = 12, kL12 = 1u << 2, kL11 = 1u << 3, kAsked = 3, kSupported = 1u << 4;     // kAsked: L1.2 and L1.1 when software
constexpr uint32_t kLongest = 0x1003;                           // 3 x 2^20 ns: what the memory may take to answer, twice (snooped or not)

// 5 bits of value in steps of 2, 10 or 100 us.
constexpr uint32_t microseconds(uint32_t value, uint32_t scale) { return value * (scale == 0 ? 2 : scale == 1 ? 10 : 100); }
// L1.2 only when the chip can wait at least this long, whatever the times below add up to. Android's setting on this tablet, read there while Wi-Fi was
// awake (2026-12-28: control 1 is 0x40df460f at the port, 0x40df000f at the chip, 223 x 1024 ns; both name 0 us as their time to switch on, as here).
// The sum alone is 86 us, because a Qualcomm root port does not name its real time (Linux, "PCI: qcom: Program correct T_POWER_ON value for L1.2 exit
// timing", November 2025). With 86 us the link went into its deepest state in the middle of a transfer, where Android's stays in L1.1.
constexpr uint64_t kLeastWait = 223 * 1024;
constexpr uint32_t restoreTime(uint32_t abilities) { return abilities >> 8 & 0xff; }                                 // us until the lanes' common voltage stands
constexpr uint32_t powerOnTime(uint32_t abilities) { return microseconds(abilities >> 19 & 31, abilities >> 16 & 3); }

// The smallest encoding of at least so many us: value << 3 | scale.
constexpr uint32_t powerOnField(uint32_t us)
{
    if (us <= 31 * 2) return (us + 1) / 2 << 3;
    if (us <= 31 * 10) return (us + 9) / 10 << 3 | 1;
    return (us > 3100 ? 31 : (us + 99) / 100) << 3 | 2;
}
// L1.2 is worth it when the device can wait at least this long. Value and scale (32^scale ns) as control 1 has them, bits 16 to 25 and 29 to 31.
constexpr uint32_t thresholdField(uint64_t ns)
{
    uint32_t scale = 0;
    uint64_t unit = 1;
    while (scale < 5 && ns > 1023 * unit) ++scale, unit *= 32;
    const uint64_t value = (ns + unit - 1) / unit;
    return uint32_t(value > 1023 ? 1023 : value) << 16 | scale << 29;
}

// Whether the root port's link status (the upper half of its Link Control) says that the link stands. A port that has lost its clock or supply reads as all
// ones, the bit for "active" with it; no width of 63 lanes exists. Reading the chip behind such a link is refused by the bus or stops the machine.
constexpr bool standing(uint32_t status) { return status != 0xffffu && status & 1u << 13; }
constexpr bool gone(uint32_t word) { return word == 0xffffffffu; }   // for a register that has all bits set only when nobody answers

template <class Io> class LinkRest {
    Io &io;
    Places at[2];
    uint32_t get(End end, uint32_t offset) const { return io.read(end, offset); }
    void set(End end, uint32_t offset, uint32_t bits, uint32_t value) { io.write(end, offset, (io.read(end, offset) & ~bits) | value); }
    // The upper half holds status bits that are cleared by writing them back.
    void control(End end, uint32_t bits, uint32_t value)
    {
        const uint32_t where = at[end].pcie + kLinkControl;
        io.write(end, where, (io.read(end, where) & 0xffff & ~bits) | value);
    }
    void forbid()
    {
        control(Point, 3, 0);
        control(Root, 3, 0);
        for (unsigned n = 2; n--;)
            if (const End end = End(n); at[end].substates) set(end, at[end].substates + kControl1, 15, 0);
    }

public:
    LinkRest(Io &registers, const Places &root, const Places &point) : io(registers), at{root, point} {}

    bool light() const { return at[Root].pcie && at[Point].pcie && (get(Root, at[Root].pcie + kLinkAbilities) & get(Point, at[Point].pcie + kLinkAbilities) & 1u << 11); }
    bool deep() const
    {
        if (!light() || !at[Root].substates || !at[Point].substates || !at[Point].latency) return false;
        constexpr uint32_t needed = kSupported | kL12 | kL11;
        return (get(Root, at[Root].substates + kAbilities) & get(Point, at[Point].substates + kAbilities) & needed) == needed &&
            (get(Root, at[Root].pcie + kDeviceControl2) & get(Point, at[Point].pcie + kDeviceControl2) & kLatencyReports);
    }

    // LEVEL 0 never, 1 L1, 2 L1.2 as well. The level that is in force now: less when an end cannot do more.
    uint32_t allow(uint32_t level)
    {
        if (!at[Root].pcie || !at[Point].pcie) return 0;
        forbid();
        if (level > 1 && !deep()) level = 1;
        if (level && !light()) level = 0;
        if (!level) return 0;
        if (level > 1) {
            const uint32_t root = get(Root, at[Root].substates + kAbilities), point = get(Point, at[Point].substates + kAbilities);
            const uint32_t restore = restoreTime(root) > restoreTime(point) ? restoreTime(root) : restoreTime(point);
            const uint32_t power = powerOnTime(root) > powerOnTime(point) ? powerOnTime(root) : powerOnTime(point);
            const uint32_t field = powerOnField(power > 10 ? power : 10);               // an end that names none means the default, 10 us
            const uint64_t sum = 1000ull * (2 + 4 + restore + (power > 10 ? power : 10));
            const uint32_t threshold = thresholdField(sum > kLeastWait ? sum : kLeastWait);
            io.write(Point, at[Point].latency + 4, kLongest << 16 | kLongest);
            for (unsigned n = 0; n < 2; ++n) {
                const End end = End(n);
                set(end, at[end].substates + kControl2, 0xfb, field);
                set(end, at[end].substates + kControl1, 0xe3ff0000, threshold);
            }
            set(Root, at[Root].substates + kControl1, 0xff00, restore << 8);            // the port's alone
            for (unsigned n = 0; n < 2; ++n) set(End(n), at[n].substates + kControl1, 15, kL12 | kL11 | kAsked);
        }
        control(Root, 3, kL1);
        control(Point, 3, kL1);
        return level;
    }
};

}  // namespace baldur_link

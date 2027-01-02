// SPDX-License-Identifier: BSD-2-Clause-Patent
// How fast the memory (LPDDR5X) and the system cache in front of it should run for what the processors do. Nothing here touches hardware
// (tests/memory_policy.cpp). The numbers are those of this tablet's device tree (qcom,memlat, qcom,llcc-ddr-vote); under Android two monitors
// decide: one by the cores' clocks and how often they miss their caches, one by the bandwidth. Here the bandwidth counter serves for both.
// A request only ever adds to those of display, GPU and codecs: the chip takes the highest.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace baldur_memory {

struct Rung { uint32_t cache, memory; };                        // kHz; 0: no request
constexpr Rung kRungs[] = {{0, 0}, {350000, 547000}, {350000, 1353000}, {533000, 1555000}, {605600, 2092000}, {806000, 3187000},
                           {933000, 3686000}, {1066000, 4224000}, {1211000, 4780000}, {1350000, 5333000}};
constexpr uint32_t kTop = sizeof kRungs / sizeof kRungs[0] - 1;

struct Step { uint32_t mhz, rung; };                            // a core with up to that clock is served by that rung
constexpr Step kSmall[] = {{787, 1}, {960, 2}, {1200, 3}, {1536, 4}, {2534, 5}, {~0u, 6}};                              // cores 0 to 5
constexpr Step kBig[] = {{614, 1}, {864, 2}, {1382, 4}, {2131, 5}, {2726, 6}, {3514, 7}, {3917, 8}, {~0u, 9}};           // cores 6 and 7
constexpr Step kCompute[] = {{2031, 1}, {~0u, 4}};              // much work, but hardly any of it needs the memory

constexpr uint32_t kUnknown = ~0u;
constexpr uint32_t kBusy = 250;                                 // per mille; below that a core's clock says nothing about its need
constexpr uint32_t kMisses = 400;                               // MB/s; a core that only waits for single lines reads 600 and more
constexpr uint32_t kPatience = 5;                               // looks

// The boot program asks for 3187 MHz on the buses MC0 and SH0 and never takes it back: nobody after it named them, so the memory ran at that speed day
// and night (424 reports, 24 to 29 December, not one below). Taken over, the request is a small one and these rungs are the least instead: for the
// tablet's own panel what the GPU asks for at rest anyway, for a monitor as before.
constexpr uint32_t kLeft[2] = {3187000, 806000};                // kHz of memory and cache, as the boot program leaves them
constexpr uint32_t kLeftMemory = 0x6119e3b3;                    // its own words for the memory: a peak of 9139 units. 9622, by the formula below, gives 3686 MHz
constexpr uint32_t kSmallRequest = 3u << 29 | 1024u << 14 | 1024u;      // of 16383: 547 MHz. PiPiGaui's port asks for this on the same tablet
constexpr uint32_t kPanelRung = 3, kMonitorRung = 5;

template <size_t N> constexpr uint32_t rungAt(const Step (&steps)[N], uint32_t mhz)
{
    for (const Step &s : steps) if (mhz <= s.mhz) return s.rung;
    return steps[N - 1].rung;
}

struct Look {
    uint32_t mhz[2], busy[2];                                   // of both clusters; per mille of the busiest core
    uint32_t bandwidth;                                         // MB/s of the last look, or kUnknown
    bool lit, touched, moving, saving;                          // the panel; a finger just now; pictures keep coming; Low Power Mode or heat
    bool boost = false;                                         // baldur-cpu-boost: a finger or pictures take the top rung
    uint8_t floors = 0;                                         // debug.baldur_cpu_floors: 0 as always, 1 lower floors, 2 none
    bool taken = false, monitor = false;                        // the boot program's request is ours; a picture on a monitor
};

class Governor {
    uint32_t now_ = 0, calm_ = 0, most_ = 0;

public:
    uint32_t rung() const { return now_; }
    uint32_t next(const Look &l)
    {
        uint32_t want = !l.lit ? 0 : l.boost && (l.touched || l.moving) ? kTop : l.floors >= 2 ? 0 : l.touched ? (l.floors ? 2 : 4) : l.moving ? (l.floors ? 1 : 3) : 0;
        const bool misses = l.bandwidth == kUnknown || l.bandwidth >= kMisses;
        for (unsigned c = 0; c < 2; ++c) {
            if (l.busy[c] < kBusy) continue;
            const uint32_t r = !misses ? rungAt(kCompute, l.mhz[c]) : c ? rungAt(kBig, l.mhz[c]) : rungAt(kSmall, l.mhz[c]);
            if (r > want) want = r;
        }
        if (l.bandwidth != kUnknown)                            // at most two fifths of what the memory can carry: 16 bytes a tick
            for (uint32_t r = want; r <= kTop; ++r) {
                want = r;
                if (uint64_t(l.bandwidth) * 1000 * 5 <= uint64_t(kRungs[r].memory) * 16 * 2 || (!r && l.bandwidth < 2000)) break;
            }
        if (const uint32_t cap = !l.lit ? 4 : l.saving ? 5 : kTop; want > cap) want = cap;
        if (const uint32_t least = !l.taken ? 0 : l.monitor ? kMonitorRung : l.lit ? kPanelRung : 0; want < least) want = least;
        if (want >= now_) return calm_ = most_ = 0, now_ = want;
        if (want > most_) most_ = want;
        if (++calm_ >= kPatience) now_ = most_, calm_ = most_ = 0;
        return now_;
    }
};

// ---- what is sent ----

// One request at a time. The boot program's is taken over only when our own rung stands, and put back before the rung goes: never a moment without either.
enum class Send { nothing, rung, take, giveBack };
inline Send step(bool ours, bool wanted, uint32_t want, uint32_t sent)
{
    if (ours && !wanted) return Send::giveBack;
    if (!ours && wanted && want <= sent) return Send::take;
    return want != sent ? Send::rung : Send::nothing;
}

struct Bus { uint32_t address, unit, width; };                  // of the command database

// As Linux's bcm-voter and dcvs_fp: committed, valid, no average, a peak in the bus's own unit. 0 kHz: the vote is taken back.
inline uint32_t vote(const Bus &bus, uint32_t khz)
{
    if (!khz || !bus.unit) return 1u << 30;
    uint64_t peak = (uint64_t(khz) * bus.width * 1000 + bus.unit - 1) / bus.unit;
    if (peak > 0x3fff) peak = 0x3fff;
    return 1u << 30 | 1u << 29 | uint32_t(peak);
}

inline uint32_t half(const uint8_t *p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8; }
inline uint32_t word(const uint8_t *p) { return half(p) | half(p + 2) << 16; }

// The bus NAME in a copy of the command database (cmd-db): address and the eight bytes that describe it.
inline bool find(const uint8_t *db, size_t bytes, const char *name, Bus *out)
{
    if (bytes < 144 || word(db + 4) != 0x0c0330dbu) return false;
    char id[8] = {};
    for (unsigned i = 0; i < 8 && name[i]; ++i) id[i] = name[i];
    for (unsigned s = 0; s < 8; ++s) {
        const uint8_t *slave = db + 8 + 16 * s;
        if (!half(slave)) break;
        const size_t heads = 144 + half(slave + 2), data = 144 + half(slave + 4), count = half(slave + 6);
        if (heads + 24 * count > bytes) return false;
        for (size_t e = 0; e < count; ++e) {
            const uint8_t *entry = db + heads + 24 * e;
            bool same = true;
            for (unsigned i = 0; i < 8; ++i) same = same && entry[i] == uint8_t(id[i]);
            if (!same) continue;
            const size_t length = half(entry + 20), at = data + half(entry + 22);
            if (length != 8 || at + 8 > bytes) return false;
            *out = {word(entry + 16), word(db + at), half(db + at + 4)};
            return out->address && out->unit && out->width;
        }
    }
    return false;
}

}  // namespace baldur_memory

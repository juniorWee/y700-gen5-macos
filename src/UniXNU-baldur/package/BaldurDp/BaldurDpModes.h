// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Pictures a monitor takes and what a DisplayPort link carries: EDID, timings, link budget, transfer units. No hardware.
//
// The EDID reader and the order in which a mode is picked follow UniXNU-iceland package/dp/IcelandDp.c (ed9dc17); the timings are those of
// VESA DMT and CTA-861. transferUnit() is written from the meaning of the registers (a transfer unit of 32 to 64 symbols carries on average a
// little more than the pixels need) and compared in tests/ with numbers of Linux's _dp_ctrl_calc_tu.
#include <stdint.h>
#include <string.h>

namespace {

struct Mode {
    uint32_t khz, millihertz;
    uint16_t w, h, hfp, hsw, hbp, vfp, vsw, vbp;
    uint8_t hneg, vneg, preferred, refused;     // refused: bits below
    uint32_t htot() const {return uint32_t(w) + hfp + hsw + hbp;}
    uint32_t vtot() const {return uint32_t(h) + vfp + vsw + vbp;}
    uint64_t bytes() const {return uint64_t(w) * 4 * h;}
};
enum : uint8_t {kNoLink = 1, kNoTmds = 2, kNoRange = 4, kNoWidth = 8, kNoWorking = 16};

constexpr unsigned kModes = 24, kEdidBytes = 512;
// One layer mixer gives one pixel for each tick of the MDP clock. That is 532 MHz here, and a tenth stays free, as in Linux (dpu_encoder_get_topology).
constexpr uint32_t kMdpKhz = 532000, kMixerKhz = kMdpKhz / 10 * 9;
constexpr uint32_t kMixerWidth = 2560, kFrameBytes = 0x2000000, kMostClock = 2 * kMdpKhz;   // one layer mixer; one frame buffer; what two mixers can draw

struct ModeList {
    Mode mode[kModes];
    unsigned count, dropped;
    uint32_t vmin, vmax, hminKhz, hmaxKhz, rangeKhz;    // the monitor's own limits, 0: none stated
    bool placeholder;                                   // an adapter's made-up EDID
    char name[14], maker[4];
    uint32_t product, widthMm, heightMm;
};

// ---- the link's budget ---------------------------------------------------------------------------------------------------------------

constexpr unsigned kRates = 4;
constexpr uint32_t kSymbolKhz[kRates] = {162000, 270000, 540000, 810000};      // symbols per second and lane; RBR, HBR, HBR2, HBR3
constexpr uint8_t kBandwidthCode[kRates] = {0x06, 0x0a, 0x14, 0x1e};
constexpr const char *kRateName[kRates] = {"RBR", "HBR", "HBR2", "HBR3"};

// 24 bits a pixel, 8 bits a symbol; 0.6 % less for the clock's spreading.
constexpr bool linkCarries(uint32_t khz, unsigned rate, unsigned lanes)
{
    return uint64_t(khz) * 24 * 1000 <= uint64_t(kSymbolKhz[rate]) * 8 * lanes * 994;
}

// num / den as 32.32
inline uint64_t fraction(uint64_t num, uint64_t den)
{
    uint64_t whole = num / den, rest = num % den;
    while (rest >> 32) {
        rest >>= 1;
        den >>= 1;
    }
    return whole << 32 | (rest << 32) / den;
}
constexpr uint32_t roundUp(uint64_t q32) {return uint32_t((q32 + 0xffffffffull) >> 32);}

struct TransferUnit {uint32_t tu, boundary, boundary2;};    // DP_TU, DP_VALID_BOUNDARY, DP_VALID_BOUNDARY_2

// Of `size` symbols a lane, `valid` carry pixels; with a second boundary the units alternate: `upper` of them with valid, `lower` with one less.
// The average has to be at least what the pixels need and as little above it as can be: what is missing at the end of a line has to be saved up
// before its start (the delay), and that must fit into the blanking.
inline TransferUnit transferUnit(const Mode &m, unsigned rate, unsigned lanes)
{
    const uint64_t link = kSymbolKhz[rate], one = 1ull << 32, exact = fraction(uint64_t(m.khz) * 24, link * lanes * 8);
    const uint32_t symbols = uint32_t(m.w) * 3, fixed = uint32_t((4 * link + m.khz - 1) / m.khz), blank = m.htot() - m.w;
    uint64_t ratio = exact;
    if (m.w % lanes && ratio < one) {
        ratio = ratio / 1000 * 1001;
        if (ratio > one) ratio = one;
    }
    // One boundary: the size with the least waste.
    uint64_t waste = ~0ull;
    uint32_t size = 32;
    for (uint32_t t = 32; t <= 64; ++t) {
        const uint64_t need = ratio * t, over = (uint64_t(roundUp(need)) << 32) - need;
        if (over < waste) waste = over, size = t;
    }
    uint32_t valid = roundUp(ratio * size);
    valid = valid ? valid : 1;
    auto delayFor = [&](uint64_t missing, uint32_t filler) {        // missing symbols, in link clocks
        const uint32_t pixels = (roundUp(missing) * 8 + 23) / 24;
        return (pixels ? uint32_t((pixels * link + m.khz - 1) / m.khz) : 0) + filler + fixed;
    };
    uint64_t missing = (uint64_t(valid) << 32) > exact * size ? ((uint64_t(valid) << 32) - exact * size) * (symbols / valid + 1) : 0;
    if (missing < one) missing = 0;
    const uint32_t delay = delayFor(missing, size - valid);
    TransferUnit found = {size - 1, valid | (delay > 1023 ? 1023 : delay) << 16, 0};
    if (waste <= 0xffff) return found;
    // Two boundaries.
    uint64_t best = waste;
    bool even = (symbols / valid) % lanes == 0;
    for (uint32_t t = 32; t <= 64; ++t) {
        const uint64_t need = ratio * t, needExact = exact * t;
        const uint32_t v = roundUp(need);
        if (v < 2 || v > t) continue;
        for (uint32_t upper = 1; upper <= 15; ++upper)
            for (uint32_t lower = 1; lower <= 15; ++lower) {
                const uint64_t average = fraction(uint64_t(upper) * v + uint64_t(lower) * (v - 1), upper + lower);
                if (average < need) continue;
                const uint64_t exactUnits = fraction(uint64_t(symbols) << 20, average >> 12);       // both shifted by 20: 32.32 again
                uint32_t units = uint32_t(exactUnits >> 32);
                if (uint32_t(exactUnits) > 0xfffff000u) ++units;
                const bool level = units % lanes == 0;
                if (even && !level) continue;
                // A line ends somewhere in the pattern: what the units that are really sent carry on average.
                const uint32_t perLane = units / lanes, rounds = perLane / (upper + lower), left = perLane % (upper + lower);
                const uint32_t carried = rounds * (upper * v + lower * (v - 1)) + (left > upper ? upper * v + (left - upper) * (v - 1) : left * v);
                const uint64_t sent = average * units, all = uint64_t(symbols) << 32, rest = all > sent ? (all - sent) / lanes : 0;
                const uint64_t effective = fraction(((uint64_t(carried) << 32) + rest) >> 12, ((uint64_t(perLane) << 32) + rest / t) >> 12);
                if (effective < need || effective - need >= best) continue;
                const uint32_t whole = roundUp(exactUnits);
                const uint32_t early = roundUp(average > needExact ? (average - needExact) * whole : 0) +
                                       roundUp((uint64_t(v) << 32) > needExact ? ((uint64_t(v) << 32) - needExact) * (upper * lanes) : 0);
                const uint32_t wait = delayFor(uint64_t(early) << 32, t - v + 1);
                if (wait > 1023 || blank <= 4 || uint64_t(wait) * m.khz > uint64_t(blank - 4) * link) continue;
                best = effective - need;
                even = true;
                found = {t - 1, v | wait << 16, 1u | (v - 1) << 1 | upper << 16 | lower << 20};
            }
    }
    return found;
}

// ---- timings known by number or by size ----------------------------------------------------------------------------------------------

struct Known {
    uint16_t w, h, ht, vt, hfp;
    uint8_t hsw, vfp, vsw, neg, vic;            // neg: bit 0 horizontal, bit 1 vertical
    uint32_t khz;
};
const Known kKnown[] = {
    {640, 480, 800, 525, 16, 96, 10, 2, 3, 1, 25175}, {720, 400, 900, 449, 18, 108, 12, 2, 1, 0, 28322}, {720, 480, 858, 525, 16, 62, 9, 6, 3, 2, 27000},
    {720, 576, 864, 625, 12, 64, 5, 5, 3, 17, 27000}, {800, 600, 1056, 628, 40, 128, 1, 4, 0, 0, 40000}, {1024, 768, 1344, 806, 24, 136, 3, 6, 3, 0, 65000},
    {1280, 720, 1650, 750, 110, 40, 5, 5, 0, 4, 74250}, {1280, 720, 1980, 750, 440, 40, 5, 5, 0, 19, 74250}, {1280, 800, 1680, 831, 72, 128, 3, 6, 1, 0, 83500},
    {1280, 1024, 1688, 1066, 48, 112, 1, 3, 0, 0, 108000}, {1360, 768, 1792, 795, 64, 112, 3, 6, 0, 0, 85500}, {1366, 768, 1792, 798, 70, 143, 3, 3, 0, 0, 85500},
    {1440, 900, 1904, 934, 80, 152, 3, 6, 1, 0, 106500}, {1600, 900, 1800, 1000, 24, 80, 1, 3, 0, 0, 108000}, {1680, 1050, 2240, 1089, 104, 176, 3, 6, 1, 0, 146250},
    {1920, 1080, 2200, 1125, 88, 44, 4, 5, 0, 16, 148500}, {1920, 1080, 2640, 1125, 528, 44, 4, 5, 0, 31, 148500}, {1920, 1080, 2750, 1125, 638, 44, 4, 5, 0, 32, 74250},
    {1920, 1080, 2640, 1125, 528, 44, 4, 5, 0, 33, 74250}, {1920, 1080, 2200, 1125, 88, 44, 4, 5, 0, 34, 74250}, {1920, 1080, 2200, 1125, 88, 44, 4, 5, 0, 63, 297000},
    {1920, 1080, 2640, 1125, 528, 44, 4, 5, 0, 64, 297000}, {1920, 1200, 2080, 1235, 48, 32, 3, 6, 2, 0, 154000}, {2560, 1080, 3000, 1100, 248, 44, 4, 5, 0, 90, 198000},
    {3840, 2160, 5500, 2250, 1276, 88, 8, 10, 0, 93, 297000}, {3840, 2160, 5280, 2250, 1056, 88, 8, 10, 0, 94, 297000}, {3840, 2160, 4400, 2250, 176, 88, 8, 10, 0, 95, 297000},
    {3840, 2160, 5280, 2250, 1056, 88, 8, 10, 0, 96, 594000}, {3840, 2160, 4400, 2250, 176, 88, 8, 10, 0, 97, 594000},
};

inline Mode ofKnown(const Known &k)
{
    return {k.khz, 0, k.w, k.h, k.hfp, k.hsw, uint16_t(k.ht - k.w - k.hfp - k.hsw), k.vfp, k.vsw, uint16_t(k.vt - k.h - k.vfp - k.vsw),
            uint8_t(k.neg & 1), uint8_t(k.neg >> 1), 0, 0};
}

// ---- EDID ----------------------------------------------------------------------------------------------------------------------------

constexpr uint8_t kEdidHeader[8] = {0, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0};

inline bool edidBlockSums(const uint8_t *block)
{
    uint8_t sum = 0;
    for (unsigned i = 0; i < 128; ++i) sum = uint8_t(sum + block[i]);
    return !sum;
}

inline void addMode(ModeList &list, Mode m)
{
    if (!m.khz || !m.w || !m.h || !m.hsw || !m.vsw || m.htot() > 16383 || m.vtot() > 16383) return;
    m.millihertz = uint32_t(uint64_t(m.khz) * 1000000 / (uint64_t(m.htot()) * m.vtot()));
    for (unsigned i = 0; i < list.count; ++i) {
        Mode &o = list.mode[i];
        if (o.w != m.w || o.h != m.h || o.khz != m.khz || o.htot() != m.htot() || o.vtot() != m.vtot()) continue;
        o.preferred |= m.preferred;
        return;
    }
    if (list.count == kModes) ++list.dropped;
    else list.mode[list.count++] = m;
}

inline bool detailedTiming(const uint8_t *d, Mode &m)
{
    if (!(d[0] | d[1])) return false;
    m = {};
    m.khz = (d[0] | uint32_t(d[1]) << 8) * 10;
    m.w = uint16_t(d[2] | (d[4] & 0xf0) << 4);
    m.h = uint16_t(d[5] | (d[7] & 0xf0) << 4);
    const uint32_t hblank = d[3] | (d[4] & 0xfu) << 8, vblank = d[6] | (d[7] & 0xfu) << 8;
    m.hfp = uint16_t(d[8] | (d[11] >> 6) << 8);
    m.hsw = uint16_t(d[9] | ((d[11] >> 4) & 3) << 8);
    m.vfp = uint16_t((d[10] >> 4) | ((d[11] >> 2) & 3) << 4);
    m.vsw = uint16_t((d[10] & 0xf) | (d[11] & 3) << 4);
    if (uint32_t(m.hfp) + m.hsw > hblank || uint32_t(m.vfp) + m.vsw > vblank || (d[17] & 0x80)) return false;   // broken, or interlaced
    m.hbp = uint16_t(hblank - m.hfp - m.hsw);
    m.vbp = uint16_t(vblank - m.vfp - m.vsw);
    if ((d[17] & 0x18) == 0x18) {
        m.hneg = !(d[17] & 2);
        m.vneg = !(d[17] & 4);
    }
    return true;
}

inline void addKnown(ModeList &list, uint32_t w, uint32_t h, uint32_t hz, uint32_t vic)
{
    vic = vic == 3 ? 2 : vic == 18 ? 17 : vic >= 103 && vic <= 107 ? vic - 10 : vic;       // the same timing with another aspect ratio
    for (const Known &k : kKnown) {
        const uint32_t lines = uint32_t(k.ht) * k.vt, rate = uint32_t((uint64_t(k.khz) * 1000 + lines / 2) / lines);
        if (vic ? k.vic == vic : k.w == w && k.h == h && rate + 1 >= hz && rate <= hz + 1) {
            addMode(list, ofKnown(k));
            return;
        }
    }
}

inline void addStandard(ModeList &list, uint8_t a, uint8_t b)
{
    if (a <= 1) return;
    const uint32_t w = (a + 31u) * 8, shape = b >> 6, h = shape == 0 ? w * 10 / 16 : shape == 1 ? w * 3 / 4 : shape == 2 ? w * 4 / 5 : w * 9 / 16;
    addKnown(list, w, h, (b & 0x3fu) + 60, 0);
}

// A DisplayID detailed timing (type I in 10 kHz steps, type VII in 1 kHz steps), as monitors above 4095 lines or 655 MHz use it.
inline void addDisplayIdTiming(ModeList &list, const uint8_t *t, uint32_t unitKhz)
{
    auto two = [t](unsigned at) {return uint32_t(t[at] | t[at + 1] << 8);};
    const uint32_t clock = (t[0] | uint32_t(t[1]) << 8 | uint32_t(t[2]) << 16) + 1, hblank = two(6) + 1, vblank = two(14) + 1;
    const uint32_t hfp = (two(8) & 0x7fff) + 1, hsw = two(10) + 1, vfp = (two(16) & 0x7fff) + 1, vsw = two(18) + 1;
    if ((t[3] & 0x10) || hfp + hsw > hblank || vfp + vsw > vblank || clock > 4000000 / unitKhz || two(4) >= 16384 || two(12) >= 16384) return;
    Mode m = {};
    m.khz = clock * unitKhz;
    m.w = uint16_t(two(4) + 1), m.h = uint16_t(two(12) + 1);
    m.hfp = uint16_t(hfp), m.hsw = uint16_t(hsw), m.hbp = uint16_t(hblank - hfp - hsw);
    m.vfp = uint16_t(vfp), m.vsw = uint16_t(vsw), m.vbp = uint16_t(vblank - vfp - vsw);
    m.hneg = !(t[9] & 0x80), m.vneg = !(t[17] & 0x80);
    addMode(list, m);
}

// Every timing the EDID names. false: not an EDID.
inline bool readEdid(const uint8_t *e, unsigned bytes, ModeList &list)
{
    memset(&list, 0, sizeof list);
    if (bytes < 128 || memcmp(e, kEdidHeader, 8) || !edidBlockSums(e)) return false;
    const uint32_t maker = uint32_t(e[8]) << 8 | e[9];
    for (unsigned i = 0; i < 3; ++i) {
        const char c = char('@' + ((maker >> (10 - 5 * i)) & 31));
        list.maker[i] = c >= 'A' && c <= 'Z' ? c : '?';
    }
    list.product = e[10] | uint32_t(e[11]) << 8;
    list.widthMm = e[21] * 10u;
    list.heightMm = e[22] * 10u;
    if (!e[21] || !e[22]) list.widthMm = list.heightMm = 0;         // one of them alone is an aspect ratio
    Mode m;
    for (unsigned at = 54; at < 126; at += 18) {
        const uint8_t *d = e + at;
        if (d[0] | d[1]) {
            if (!detailedTiming(d, m)) continue;
            m.preferred = at == 54;
            if (at == 54 && (d[12] | d[13] | d[14])) list.widthMm = d[12] | (d[14] & 0xf0u) << 4, list.heightMm = d[13] | (d[14] & 0xfu) << 8;
            addMode(list, m);
        } else if (d[3] == 0xfd) {
            const uint32_t more = e[19] >= 4 ? d[4] : 0;            // EDID 1.4: 255 is added to a limit
            list.vmin = d[5] + ((more & 3) == 3 ? 255u : 0), list.vmax = d[6] + (more & 2 ? 255u : 0);
            list.hminKhz = d[7] + ((more & 0xc) == 0xc ? 255u : 0), list.hmaxKhz = d[8] + (more & 8 ? 255u : 0);
            list.rangeKhz = d[9] == 0xff ? 0 : d[9] * 10000u;
        } else if (d[3] == 0xfc) {
            unsigned n = 0;
            for (; n < 13 && d[5 + n] != 0x0a; ++n) list.name[n] = d[5 + n] >= 0x20 && d[5 + n] < 0x7f ? char(d[5 + n]) : '?';
            while (n && list.name[n - 1] == ' ') --n;
            list.name[n] = 0;
        } else if (d[3] == 0xfa) {
            for (unsigned k = 5; k < 17; k += 2) addStandard(list, d[k], d[k + 1]);
        }
    }
    for (unsigned k = 38; k < 54; k += 2) addStandard(list, e[k], e[k + 1]);
    if (e[35] & 0x80) addKnown(list, 720, 400, 70, 0);
    if (e[35] & 0x20) addKnown(list, 640, 480, 60, 0);
    if (e[35] & 0x01) addKnown(list, 800, 600, 60, 0);
    if (e[36] & 0x08) addKnown(list, 1024, 768, 60, 0);
    for (unsigned b = 1; b * 128 + 128 <= bytes; ++b) {
        const uint8_t *x = e + 128 * b;
        if (!edidBlockSums(x)) continue;
        if (x[0] == 0x02) {                                         // CTA-861
            const unsigned end = x[2] >= 4 && x[2] <= 127 ? x[2] : 4;
            for (unsigned i = 4; i < end; i += (x[i] & 31u) + 1)
                for (unsigned k = 1; (x[i] >> 5) == 2 && k <= (x[i] & 31u) && i + k < end; ++k) {
                    const uint32_t v = x[i + k];
                    if (v) addKnown(list, 0, 0, 0, v >= 129 && v <= 192 ? v & 0x7f : v);
                }
            for (unsigned at = end; at + 18 <= 127 && x[2]; at += 18)
                if (detailedTiming(x + at, m)) addMode(list, m);
        } else if (x[0] == 0x70) {                                  // DisplayID section: version, length, type, extensions, blocks
            const unsigned end = 5u + x[2] < 126 ? 5u + x[2] : 126;
            for (unsigned i = 5; i + 3 <= end && x[i + 2]; i += 3u + x[i + 2])
                for (unsigned k = i + 3; (x[i] == 0x03 || x[i] == 0x22) && k + 20 <= end && k + 20 <= i + 3 + x[i + 2]; k += 20)
                    addDisplayIdTiming(list, x + k, x[i] == 0x22 ? 1 : 10);
        }
    }
    list.placeholder = (e[8] == 0x63 && e[9] == 0x18) || (!(e[10] | e[11]) && !(e[21] | e[22]));
    return true;
}

// ---- which one -----------------------------------------------------------------------------------------------------------------------

// A narrow picture needs both as well when it is fast: 2560x1440 at 144 Hz is 592 MHz, and one mixer alone lets the interface run dry (a red screen).
inline bool twoMixers(const Mode &m) {return m.w > kMixerWidth || m.khz > kMixerKhz;}
// Two pixels a clock: only where one pixel a clock is not enough, or two mixers deliver them, and only when the line divides.
inline bool wideBus(const Mode &m) {return twoMixers(m) || m.khz > 300000;}
inline bool halves(const Mode &m) {return !((m.w | m.hsw | (m.hfp + m.hbp)) & 1);}

inline uint8_t refusal(const ModeList &list, const Mode &m, unsigned rate, unsigned lanes, uint32_t tmdsKhz, uint32_t widest)
{
    const uint32_t lineKhz = m.khz / m.htot();
    uint8_t why = m.refused & kNoWorking;
    if (!linkCarries(m.khz, rate, lanes)) why |= kNoLink;
    if (tmdsKhz && m.khz > tmdsKhz) why |= kNoTmds;
    if (list.vmax && (m.millihertz + 500 < list.vmin * 1000 || m.millihertz > list.vmax * 1000 + 500 || lineKhz + 1 < list.hminKhz ||
                      (list.hmaxKhz && lineKhz > list.hmaxKhz + 1) || (list.rangeKhz && m.khz > list.rangeKhz)))
        why |= m.preferred ? 0 : kNoRange;                          // what a monitor prefers it can show, whatever its limits say
    if (m.w > widest || m.w > 2 * kMixerWidth || m.bytes() > kFrameBytes || (wideBus(m) && !halves(m)) || m.khz > kMostClock || (m.w & 1)) why |= kNoWidth;
    return why;
}

inline uint64_t rank(const ModeList &list, const Mode &m, bool plain)
{
    const bool sixty = m.millihertz >= 59000 && m.millihertz <= 61000, plainOne = m.w == 1920 && m.h == 1080 && sixty;
    const bool first = plain || list.placeholder ? plainOne : m.preferred != 0;
    return (first ? 1ull << 63 : 0) | (sixty ? 1ull << 62 : 0) | uint64_t(m.w) * m.h << 24 | m.millihertz >> 8;
}

// Marks what does not work over this link and returns the best of the rest; -1: none. plain: 1920x1080 at 60 Hz first, whatever is preferred.
inline int pickMode(ModeList &list, unsigned rate, unsigned lanes, uint32_t tmdsKhz, uint32_t widest, bool plain)
{
    int best = -1;
    uint64_t most = 0;
    for (unsigned i = 0; i < list.count; ++i) {
        Mode &m = list.mode[i];
        m.refused = refusal(list, m, rate, lanes, tmdsKhz, widest);
        if (m.refused || rank(list, m, plain) < most) continue;
        most = rank(list, m, plain);
        best = int(i);
    }
    return best;
}

}  // namespace

// SPDX-License-Identifier: BSD-2-Clause-Patent
// Which clock level a cluster needs for what it does right now. Nothing here touches hardware (tests/load_policy.cpp).
// Up at once, down only after a while of less: a picture that comes too late is seen, a few milliseconds at too high a clock are not.
#pragma once
#include <stdint.h>

namespace baldur_load {

constexpr uint32_t kFull = 900;         // per mille: nobody knows how much more a core this busy could use
constexpr uint32_t kComfort = 700;      // a core is given a clock at which it is this busy
constexpr uint32_t kPatience = 5;       // looks (100 ms)

struct Shape {                          // the levels' clocks lie close to a line: MHz = base + step * level
    uint32_t base, step;
    uint32_t mhz(uint32_t level) const { return base + step * level; }
    uint32_t level(uint32_t mhz) const { return mhz <= base ? 1 : (mhz - base + step - 1) / step; }
};
// Measured on the tablet (measuredMHz): cluster 0 level 9: 1440, 15: 2111, 21: 2899, 27: 3628; cluster 1 level 8: 1745, 16: 3126, 20: 3853,
// 26: 4386. Between them the line is at or below the real clock, so a level is never too low.
constexpr Shape kShape[2] = {{340, 121}, {571, 146}};

struct Look {
    uint32_t top, limit;                // the highest level, and the one temperature, battery and Low Power Mode allow
    uint32_t busy;                      // per mille of the last look, of the cluster's busiest core
    bool lit, touched, moving;          // the panel; a finger within the last second; pictures keep coming
    bool boost = false;                 // baldur-cpu-boost: a finger or pictures take the highest level allowed, at once
    uint8_t floors = 0;                 // debug.baldur_cpu_floors: 0 as always, 1 lower floors, 2 hardly any (by the work alone)
};
constexpr uint8_t kFloors[3][4] = {{20, 78, 58, 30}, {20, 50, 30, 15}, {4, 4, 4, 4}};   // percent of the top level: dark, touched, moving, still

// The level that is kept however little there is to do.
inline uint32_t least(const Look &l)
{
    if (l.boost && l.lit && (l.touched || l.moving)) return l.limit ? l.limit : 1;
    const uint8_t *f = kFloors[l.floors < 3 ? l.floors : 0];
    const uint32_t percent = !l.lit ? f[0] : l.touched ? f[1] : l.moving ? f[2] : f[3], level = l.top * percent / 100;
    return level ? level : 1;
}

class Governor {
    uint32_t calm = 0, most = 0;

public:
    uint32_t next(const Shape &shape, uint32_t now, const Look &l)
    {
        uint32_t want = l.busy >= kFull ? l.top : shape.level(uint32_t(uint64_t(shape.mhz(now)) * l.busy / kComfort));
        if (const uint32_t floor = least(l); want < floor) want = floor;
        if (want >= now) calm = most = 0;
        else {
            if (want > most) most = want;
            if (++calm < kPatience) want = now;
            else want = now - most > 1 ? most : now, calm = most = 0;       // one level less is not worth a message
        }
        return want < l.limit ? want : l.limit ? l.limit : 1;
    }
};

// Busy per mille from a core's idle time over the last look. The two are read at slightly different moments.
inline uint32_t busyOf(uint64_t idleBefore, uint64_t idleNow, uint64_t span)
{
    const uint64_t idle = idleNow > idleBefore ? idleNow - idleBefore : 0;
    return !span ? 0 : idle >= span ? 0 : uint32_t((span - idle) * 1000 / span);
}

}  // namespace baldur_load

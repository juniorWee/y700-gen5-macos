// SPDX-License-Identifier: BSD-2-Clause-Patent
// What the ring shows: the user's choice and the state of the tablet in, a look out. No kernel calls.
#pragma once
#include "RingCommand.h"

namespace baldur_ring {

enum class Mode : uint8_t {Off, One, Battery, Heat, Cycle, Turn};
constexpr unsigned kModes = 6;
constexpr const char *kModeName[kModes] = {"off", "one colour", "battery", "temperature", "slow colour cycle", "rotating colours"};

struct Choice {
    Mode mode = Mode::Off;
    uint32_t colour = 0xffffff;                 // of "one colour", 0xRRGGBB
    bool onlyOnCable = false;
};

struct World {
    bool lit = true, asleep = false, closing = false;
    int percent = -1;                           // -1: not known
    bool charging = false, cable = false;
    int32_t deci = -1000;                       // the battery's temperature in tenths of a degree; -1000: not known
};

enum class Kind : uint8_t {Dark, Steady, Breathing, Changing, Turning};
constexpr const char *kKindName[] = {"dark", "steady", "breathing", "changing colours", "turning colours"};
struct Look {
    Kind kind = Kind::Dark;
    uint32_t colour = 0;
    bool operator==(const Look &o) const {return kind == o.kind && colour == o.colour;}
};

// Half of full scale with 10 mA: 5 mA in the mean for a colour at its brightest, a sixth of what the vendor's software may take.
constexpr uint8_t kLevel = 128, kLow = 12;

// The charge in percent from which each colour counts, and the temperature in tenths of a degree. The way back is a little lower, so that a value
// at a border does not make the ring blink: every new command leaves it dark for about a twentieth of a second.
constexpr int kChargeFrom[] = {16, 36, 66, 90}, kChargeBack = 1;
constexpr uint32_t kChargeColour[] = {0xff0000, 0xff5000, 0xffb000, 0x80ff00, 0x00ff00};
constexpr int kHeatFrom[] = {280, 320, 360, 400, 440}, kHeatBack = 10;
constexpr uint32_t kHeatColour[] = {0x0000ff, 0x00c0ff, 0x00ff40, 0xffc000, 0xff5000, 0xff0000};

template <unsigned N>
constexpr unsigned bandOf(int value, const int (&from)[N], int back, unsigned before)
{
    unsigned band = 0;
    while (band < N && value >= from[band] - (before != ~0u && before > band ? back : 0)) ++band;
    return band;
}

class Policy {
    unsigned charge_ = ~0u, heat_ = ~0u;        // the bands shown last; ~0: none

public:
    constexpr Policy() = default;
    Look look(const Choice &c, const World &w)
    {
        if (w.closing || w.asleep || c.mode == Mode::Off || (c.onlyOnCable && !w.cable)) return {};
        if (!w.lit && !(c.mode == Mode::Battery && w.charging)) return {};
        switch (c.mode) {
        case Mode::One:
            return c.colour ? Look{Kind::Steady, c.colour & 0xffffff} : Look{};
        case Mode::Battery:
            if (w.percent < 0) return {};
            charge_ = bandOf(w.percent, kChargeFrom, kChargeBack, charge_);
            return {w.charging ? Kind::Breathing : Kind::Steady, kChargeColour[charge_]};
        case Mode::Heat:
            if (w.deci <= -1000) return {};
            heat_ = bandOf(w.deci, kHeatFrom, kHeatBack, heat_);
            return {Kind::Steady, kHeatColour[heat_]};
        case Mode::Cycle: return {Kind::Changing, 0};
        case Mode::Turn: return {Kind::Turning, 0};
        default: return {};
        }
    }
};

// The look as a command. False: there is none (dark).
inline bool commandFor(const Look &look, Command *out)
{
    static constexpr Fade kSteady[] = {{500, kLevel, kLevel}};
    static constexpr Fade kBreath[] = {{2000, kLow, kLevel}, {400, kLevel, kLevel}, {2000, kLevel, kLow}, {400, kLow, kLow}};
    static constexpr uint32_t kWheel[] = {0xff0000, 0xff6000, 0xc0c000, 0x20ff00, 0x00ff80, 0x00a0ff, 0x0010ff, 0x8000ff, 0xff0080};
    static constexpr uint32_t kSlow[] = {0xff0000, 0xffa000, 0x00ff00, 0x00c0ff, 0x0000ff, 0xc000ff};
    switch (look.kind) {
    case Kind::Steady: return out->fades(colourOf(look.colour), kSteady, 1);
    case Kind::Breathing: return out->fades(colourOf(look.colour), kBreath, 4);
    case Kind::Changing: return out->changing(3000, kSlow, 6, kLevel);
    case Kind::Turning: return out->turning(3000, kWheel, 9, kLevel);
    default: return false;
    }
}

}  // namespace baldur_ring

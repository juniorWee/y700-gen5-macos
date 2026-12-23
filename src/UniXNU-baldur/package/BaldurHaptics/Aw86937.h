// SPDX-License-Identifier: BSD-2-Clause-Patent
// Awinic AW86937, the driver chip of one vibration motor (an LRA, 170 Hz). Plays short waves out of its own memory: one register write starts
// a wave, the chip ends it by itself. Nothing here can make it repeat or run on: the loop count is always "once", and the playing modes that
// go on for as long as nobody stops them (RTP, CONT) are never selected. No IOKit in this file: the tests run it against a model of the chip.
//
// `Bus` offers: int write(uint8_t address, const uint8_t *bytes, unsigned n)   register first, then values; 0 or an error
//               int read(uint8_t address, uint8_t reg, uint8_t *bytes, unsigned n)
//               void wait(unsigned us)
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace baldur_aw {

// ---------------------------------------------------------------- limits, from live.dts (haptic_hv_l@5A, haptic_hv_r@5B)

constexpr uint32_t kBoostMv = 8500;             // aw8693x_bst_vol_default; Android's "vmax" says the same
constexpr uint32_t kRatedMv = 1000;             // aw8693x_cont_lra_vrms: what the motor takes for as long as one likes
constexpr uint8_t kBoostCode = (kBoostMv - 6000) / 250 + 5;
constexpr uint8_t kFullGain = 0x80;             // what Android plays its clicks with
static_assert(kBoostCode == 0x0f, "8.5 V");

// ---------------------------------------------------------------- registers

enum Register : uint8_t {
    kReset = 0x00, kEvents = 0x02, kEventMask = 0x03, kPlay1 = 0x06, kPlay2 = 0x07, kPlay3 = 0x08, kPlay4 = 0x09, kWave1 = 0x0a, kWave2 = 0x0b,
    kLoops = 0x12, kCont1 = 0x18, kCont5 = 0x1c, kCont10 = 0x21, kBaseHigh = 0x2d, kBaseLow = 0x2e, kState = 0x3f, kMemoryAddress = 0x40,
    kMemory = 0x42, kSystem3 = 0x45, kSystem4 = 0x46, kPwm1 = 0x48, kPwm3 = 0x4a, kPwm4 = 0x4b, kBattery = 0x4c, kDetect1 = 0x4d, kDetect2 = 0x4e,
    kUnderVoltage = 0x56, kId = 0x57, kRevision = 0x59, kLock = 0x5e, kAnalog10 = 0x6f, kAnalog11 = 0x70, kAnalog13 = 0x72, kAnalog18 = 0x77,
    kAnalog24 = 0x7d,
};
constexpr uint16_t kChip = 0x9370;
constexpr uint8_t kBoostBits = 0x7f, kBoostOn = 1u << 5;                                 // kPlay1: 6:5 boost mode, 4:0 its voltage
constexpr uint8_t kModeBits = 0x03, kStopMode = 3, kBrakeBoost = 1u << 2, kAutoBoost = 1u << 4;   // kPlay3; mode 0 is "memory"
constexpr uint8_t kGo = 1, kMemoryOpen = 1u << 2, kStandby = 1u << 5;
constexpr uint8_t kFaults = 0xa6;               // over-temperature, over-current, low supply, boost shorted; the rest is news. Boost too high
                                               // (0x40) too: the chip reports it after nearly every click, under Android as well (0x41, 2026-12-23)
constexpr uint8_t kBase = 0x08;                 // the waves lie at 0x0800

enum Error : int { kOk = 0, kNoChip = -19, kNotKept = -84, kStillPlaying = -110, kFaulty = -5 };

// ---------------------------------------------------------------- the waves

// 24000 samples a second, one period of 141 samples = 170.2 Hz. The first part sets the mass swinging, the second one, turned round, stops it:
// without that it rings on for 40 to 70 ms and feels like a buzz, not like a click.
constexpr unsigned kPeriod = 141, kPeak = 120;
struct Shape {
    unsigned drive, counter;                    // samples
    unsigned strength;                          // of the counter part, in 64ths
    constexpr unsigned length() const {return drive + counter;}
};
constexpr Shape kShapes[] = {
    {141, 141, 48},                             // wave 1, for a key: 11.8 ms
    {212, 140, 61},                             // wave 2, for a long press: 14.7 ms, fuller
};
constexpr unsigned kWaves = sizeof kShapes / sizeof *kShapes;
constexpr unsigned kHeader = 1 + 4 * kWaves, kLongestUs = (kShapes[0].length() > kShapes[1].length() ? kShapes[0] : kShapes[1]).length() * 1000 / 24;
static_assert(kLongestUs <= 20000, "a click is over within 20 ms");

struct Bank {
    uint8_t bytes[kHeader + kShapes[0].length() + kShapes[1].length()];
    uint32_t heatUs[kWaves];                    // see heat()
};
constexpr Bank makeBank()
{
    Bank bank = {};
    unsigned at = kHeader;
    bank.bytes[0] = 0x80 | kWaves;
    for (unsigned w = 0; w < kWaves; ++w) {
        const Shape &shape = kShapes[w];
        const unsigned begin = kBase * 256u + at, end = begin + shape.length() - 1;
        const uint8_t entry[4] = {uint8_t(begin >> 8), uint8_t(begin), uint8_t(end >> 8), uint8_t(end)};
        for (unsigned i = 0; i < 4; ++i) bank.bytes[1 + 4 * w + i] = entry[i];
        // A sine without floating point: s(n+1) = 2 cos(w) s(n) - s(n-1), numbers times 2^30.
        constexpr int64_t kTwoCos = 2145351833, kSinus = 47831818;                      // 2 cos and sin of 2 pi / 141
        int64_t before = -kSinus * kPeak, now = 0;
        uint64_t squares = 0;
        for (unsigned i = 0; i < shape.length(); ++i) {
            int64_t sample = now;
            if (i >= shape.drive) sample = -sample * int64_t(shape.strength) / 64;
            const int64_t rounded = (sample + (sample < 0 ? -(int64_t(1) << 29) : int64_t(1) << 29)) / (int64_t(1) << 30);
            bank.bytes[at++] = uint8_t(rounded);
            squares += uint64_t(rounded * rounded);
            const int64_t next = ((kTwoCos * (now >> 8)) >> 22) - before;
            before = now;
            now = next;
        }
        bank.heatUs[w] = uint32_t(squares * (kBoostMv * kBoostMv / 1000) / (128 * 128) / (kRatedMv * kRatedMv / 1000) * 1000 / 24);
    }
    return bank;
}
inline constexpr Bank kBank = makeBank();

// How much a wave warms the motor: the time in microseconds that its rated voltage takes for the same heat.
constexpr uint32_t heat(unsigned wave, uint8_t gain)
{
    return uint32_t(uint64_t(kBank.heatUs[wave - 1]) * gain * gain / (kFullGain * kFullGain));
}
// Never warmer than the rated voltage would make it: heat is paid back 1:1 with time, three seconds of it may be spent at once.
struct Budget {
    static constexpr uint64_t kMost = 3000000;
    uint64_t left = kMost, since = 0;           // microseconds
    bool spend(uint64_t nowUs, uint32_t cost)
    {
        if (nowUs > since) {
            left += nowUs - since;
            if (left > kMost) left = kMost;
        }
        since = nowUs;
        if (left < cost) return false;
        left -= cost;
        return true;
    }
};

// ---------------------------------------------------------------- one chip

template <typename Bus> class Chip {
public:
    uint8_t address = 0, revision = 0, events = 0;
    uint16_t id = 0;

    constexpr Chip(Bus &b, uint8_t a) : address(a), bus(b) {}

    int identify()
    {
        uint8_t bytes[3] = {};
        const int error = bus.read(address, kId, bytes, 3);
        if (error) return error;
        id = uint16_t(bytes[0] << 8 | bytes[1]);
        revision = bytes[2];
        return id == kChip ? kOk : kNoChip;
    }

    // From reset to "one register write plays the wave". Everything that matters for the drive is read back.
    int prepare()
    {
        armedWave = armedGain = 0;
        int error = identify();
        if (error) return error;
        if ((error = set(kReset, 0xaa))) return error;
        bus.wait(3000);
        if ((error = identify()) || (error = stop())) return error;
        if ((error = settings()) || (error = fillMemory()) || (error = arm())) return error;
        return bus.read(address, kEvents, &events, 1);          // reading clears what the reset has left
    }

    // Before a click: is the chip still set the way it was left? One that lost its supply for a moment has forgotten its voltage and its waves.
    int check()
    {
        uint8_t now[6] = {};
        const int error = bus.read(address, kPlay1, now, 6);
        if (error) return error;
        const bool kept = (now[0] & kBoostBits) == (kBoostOn | kBoostCode) && now[1] == armedGain && armedGain <= kFullGain &&
                          (now[2] & (kModeBits | kBrakeBoost | kAutoBoost)) == kAutoBoost && now[4] == armedWave && !now[5];
        return kept && armedWave ? kOk : kNotKept;
    }
    int choose(uint8_t wave, uint8_t gain)
    {
        if (wave < 1 || wave > kWaves || gain > kFullGain) return kNotKept;
        int error = gain == armedGain ? kOk : set(kPlay2, gain);
        if (error) return error;
        armedGain = gain;
        if (wave != armedWave) error = set(kWave1, wave);
        if (!error) armedWave = wave;
        return error;
    }
    int go() {return set(kPlay4, kGo);}

    int resting(bool *yes)
    {
        uint8_t state = 0;
        const int error = bus.read(address, kState, &state, 1);
        *yes = !error && !(state & 0x0f);
        return error;
    }
    // Faults since the last look; reading clears them.
    int faults()
    {
        const int error = bus.read(address, kEvents, &events, 1);
        return error ? error : events & kFaults ? kFaulty : kOk;
    }
    // Ends whatever plays, within 20 ms or not at all. The mode has to be set back afterwards (arm).
    int stop()
    {
        bool still = false;
        armedWave = 0;
        int error = change(kPlay3, kModeBits, kStopMode);
        if (!error) error = go();
        for (unsigned i = 0; !error && i < 8; ++i) {
            if ((error = resting(&still)) || still) return error;
            bus.wait(2000);
        }
        if (error) return error;
        if ((error = change(kSystem3, kStandby, kStandby)) || (error = change(kSystem3, kStandby, 0)) || (error = resting(&still))) return error;
        return still ? kOk : kStillPlaying;
    }
    int arm()
    {
        int error = change(kPlay3, kModeBits | kBrakeBoost | kAutoBoost, kAutoBoost);
        if (!error) error = change(kPlay1, kBoostBits, kBoostOn | kBoostCode);
        if (!error) error = set(kPlay2, 0);                     // silent until a click chooses its strength
        if (!error) error = set(kWave1, 1);
        if (!error) error = set(kWave2, 0);
        if (!error) error = change(kLoops, 0xf0, 0);            // once
        if (error) return error;
        armedWave = 1;
        armedGain = 0;
        uint8_t loops = 0xff;
        if ((error = bus.read(address, kLoops, &loops, 1))) return error;
        return loops & 0xf0 ? kNotKept : check();
    }

private:
    Bus &bus;
    uint8_t armedWave = 0, armedGain = 0;

    int set(uint8_t reg, uint8_t value)
    {
        const uint8_t bytes[2] = {reg, value};
        return bus.write(address, bytes, 2);
    }
    int change(uint8_t reg, uint8_t mask, uint8_t value)
    {
        uint8_t now = 0;
        const int error = bus.read(address, reg, &now, 1);
        return error ? error : set(reg, uint8_t((now & ~mask) | value));
    }

    struct Setting {uint8_t reg, mask, value;};
    int settings()
    {
        static constexpr Setting kPlain[] = {
            {kEventMask, 0xff, 0xff},           // no interrupts: this driver asks
            {kSystem4, 0x61, 0x41},             // 24000 samples a second, gain may change at any time
            {kCont1, 0x80, 0x00}, {kCont5, 0x0f, 0x08}, {kCont10, 0xff, 0x04},      // the DT's braking values, for a mode not used here
            {kPwm1, 0x80, 0x00}, {kPwm3, 0xff, 0x80 | 0x3f}, {kPwm4, 0xff, 0x32},   // output off if a level stays up for too long
            {kDetect1, 0x70, 0x30}, {kDetect2, 0x07, 0x02}, {kBattery, 0x40, 0x00},
        };
        static constexpr Setting kAnalog[] = {
            {kUnderVoltage, 0x03, 0x00}, {kAnalog10, 0xff, 0x1c}, {kAnalog11, 0xff, 0x0e}, {kAnalog13, 0xff, 0x03}, {kAnalog18, 0xff, 0x80},
            {kAnalog24, 0xff, 0x41},
        };
        int error = kOk;
        for (const Setting &s : kPlain)
            if (!error) error = s.mask == 0xff ? set(s.reg, s.value) : change(s.reg, s.mask, s.value);
        if (error || (error = set(kLock, 0x7d))) return error;
        for (const Setting &s : kAnalog)
            if (!error) error = s.mask == 0xff ? set(s.reg, s.value) : change(s.reg, s.mask, s.value);
        const int locked = set(kLock, 0x00);                    // whatever happened in between
        return error ? error : locked;
    }

    int fillMemory()
    {
        constexpr unsigned kPiece = 32;
        int error = change(kSystem3, kMemoryOpen, kMemoryOpen);
        if (error) return error;
        bus.wait(2000);
        static constexpr uint8_t kStart[3] = {kMemoryAddress, kBase, 0};
        error = change(kBaseHigh, 0x1f, kBase);
        if (!error) error = set(kBaseLow, 0);
        if (!error) error = bus.write(address, kStart, 3);
        for (unsigned at = 0; !error && at < sizeof kBank.bytes; at += kPiece) {
            uint8_t bytes[1 + kPiece] = {kMemory};
            unsigned n = 0;
            for (; n < kPiece && at + n < sizeof kBank.bytes; ++n) bytes[1 + n] = kBank.bytes[at + n];
            error = bus.write(address, bytes, 1 + n);
        }
        if (!error) error = bus.write(address, kStart, 3);
        for (unsigned at = 0; !error && at < sizeof kBank.bytes; at += kPiece) {
            uint8_t bytes[kPiece] = {};
            const unsigned n = sizeof kBank.bytes - at < kPiece ? unsigned(sizeof kBank.bytes) - at : kPiece;
            error = bus.read(address, kMemory, bytes, n);
            for (unsigned i = 0; !error && i < n; ++i)
                if (bytes[i] != kBank.bytes[at + i]) error = kNotKept;
        }
        const int closed = change(kSystem3, kMemoryOpen, 0);
        return error ? error : closed;
    }
};

}  // namespace baldur_aw

// SPDX-License-Identifier: BSD-2-Clause-Patent
// The active pen (Lenovo Tab Pen Plus AP500U) of the NT36536: from the controller's 14 bytes to a HID report macOS takes as a drawing tablet's.
// Pure code for the host tests; BaldurTouch.cpp feeds it and sends what comes out.
//
// The block follows the fingers in the same event buffer, at byte 65 (numbers big endian):
//   0      0x01 or 0x02 pen data, 0xf0 the pen's address, 0xf1 its ID (both come when it is lifted, and tell nothing), 0xff no pen
//   1-4    x 0..19039 and y 0..30399 of the upright panel, a tenth of a pixel       5-6  pressure 0..4095
//   7, 8   tilt in degrees, signed: along y, and along x the other way round         9-10 distance, not 0 while the pen hovers
//   11     bit 0 and 1: the two buttons       12  the pen's battery                  13   makes the sum of all 14 bytes 0
// Facts: joonhoekim/tb323fu-linux patches 0025, 0053, 0143 and 0145 with issue 16 (a user with this tablet and this pen: position, 4096 levels,
// tilt, both buttons; Linux sends the controller no command for it), and nvt_36xxx.ko of this tablet's Android. No code of either.
//
// The descriptor's shape is the one lenzhang/UniXNU-xiaomipad8pro wrote and yzddmr6 uses on another tablet with macOS 27: one Pen collection with
// one Stylus in it and no touch screen's properties. Apple's published IOHIDEventDriver.cpp and IOHIDEventService.cpp (IOHIDFamily) then make
// of every report a tablet pointer event with pressure and tilt and an absolute pointer event, and a proximity event whenever "In Range" changes.
#pragma once
#include <stdint.h>
#include "../BaldurGopDisplay/PanelHold.h"

namespace baldur_pen {

constexpr unsigned kAt = 65, kBlock = 14, kFrame = kAt + kBlock;       // the host commands' byte is behind it, at 80
constexpr int32_t kMaxX = 19039, kMaxY = 30399, kMaxPressure = 4095, kMaxTilt = 60, kFull = 32767;
constexpr uint32_t kVendorId = 0x1af4, kProductId = 0x5055, kLocationId = 0x50454e30;   // 'PEN0'
constexpr unsigned kReport = 10;
enum : uint8_t {kTip = 1, kBarrel = 2, kEraser = 4, kInvert = 8, kInRange = 16};

// ---- HID ----
struct Descriptor {
    uint8_t bytes[128];
    unsigned length;
};
constexpr Descriptor makeDescriptor()
{
    Descriptor d = {};
    unsigned n = 0;
    auto item = [&](uint8_t tag, int32_t value, unsigned size = 1) {
        d.bytes[n++] = uint8_t(tag | size);
        for (unsigned i = 0; i < size; ++i) d.bytes[n++] = uint8_t(uint32_t(value) >> (8 * i));
    };
    item(0x04, 0x0d), item(0x08, 0x02), item(0xa0, 1);                  // Digitizer, Pen, Collection (Application)
    item(0x84, 1);                                                      //   Report ID 1
    item(0x08, 0x20), item(0xa0, 2);                                    //   Stylus, Collection (Logical)
    const uint8_t switches[] = {0x42, 0x44, 0x45, 0x3c, 0x32};          //     Tip, Barrel, Eraser, Invert, In Range: in the order of the bits above
    for (uint8_t usage : switches) item(0x08, usage);
    item(0x14, 0), item(0x24, 1), item(0x64, 0), item(0x74, 1), item(0x94, 5), item(0x80, 2);
    item(0x94, 3), item(0x80, 3);                                       //     three bits of nothing
    item(0x04, 0x01), item(0x08, 0x30), item(0x08, 0x31);               //     Generic Desktop, X, Y
    item(0x24, kFull, 2), item(0x74, 16), item(0x94, 2), item(0x80, 2);
    item(0x04, 0x0d), item(0x08, 0x30);                                 //     Digitizer, Tip Pressure
    item(0x24, kMaxPressure, 2), item(0x94, 1), item(0x80, 2);
    item(0x08, 0x3d), item(0x08, 0x3e);                                 //     X Tilt, Y Tilt, in degrees
    item(0x14, -kMaxTilt), item(0x24, kMaxTilt), item(0x64, 0x14), item(0x74, 8), item(0x94, 2), item(0x80, 2);
    d.bytes[n++] = 0xc0;
    d.bytes[n++] = 0xc0;
    d.length = n;
    return d;
}
constexpr Descriptor kDescriptor = makeDescriptor();

// ---- the controller's block ----
enum class Kind : uint8_t {Data, Away, Other, Broken};                  // Other: an ID, or something this file does not know
struct Sample {
    int32_t x = 0, y = 0, pressure = 0, distance = 0, tiltX = 0, tiltY = 0;    // of the upright panel; tilt to the right and to the bottom is positive
    bool barrel = false, second = false;
};

inline Kind decode(const uint8_t *p, Sample &s)
{
    if (p[0] == 0xff) return Kind::Away;
    if (p[0] != 1 && p[0] != 2) return Kind::Other;
    uint8_t sum = 0;
    for (unsigned i = 0; i < kBlock; ++i) sum = uint8_t(sum + p[i]);
    if (sum) return Kind::Broken;
    const int32_t x = p[1] << 8 | p[2], y = p[3] << 8 | p[4], pressure = p[5] << 8 | p[6];
    if (x > kMaxX + 1 || y > kMaxY + 1) return Kind::Broken;
    auto tilt = [](int32_t v) { return v > kMaxTilt ? kMaxTilt : v < -kMaxTilt ? -kMaxTilt : v; };
    s.x = x > kMaxX ? kMaxX : x;
    s.y = y > kMaxY ? kMaxY : y;
    s.pressure = pressure > kMaxPressure ? kMaxPressure : pressure;
    s.distance = p[9] << 8 | p[10];
    s.tiltX = tilt(-int32_t(int8_t(p[8])));
    s.tiltY = tilt(int8_t(p[7]));
    s.barrel = p[11] & 1;
    s.second = p[11] & 2;
    return s.pressure || s.distance ? Kind::Data : Kind::Away;
}

// Turned as the desktop is seen (PanelHold.h: 0 and 180 are the upright ones), so the tilt is turned with it.
inline void pack(const Sample &s, uint8_t flags, uint32_t turn, uint8_t out[kReport])
{
    int32_t x = s.x, y = s.y, tx = s.tiltX, ty = s.tiltY, w = kMaxX, h = kMaxY;
    baldur_hold::point(turn, kMaxX + 1, kMaxY + 1, x, y);
    if (turn == 90) w = kMaxY, h = kMaxX, tx = -s.tiltY, ty = s.tiltX;
    else if (turn == 180) tx = -s.tiltX, ty = -s.tiltY;
    else if (turn == 270) w = kMaxY, h = kMaxX, tx = s.tiltY, ty = -s.tiltX;
    const bool here = flags & kInRange;
    const uint32_t ux = uint32_t(x) * uint32_t(kFull) / uint32_t(w), uy = uint32_t(y) * uint32_t(kFull) / uint32_t(h), p = here && (flags & kTip) ? uint32_t(s.pressure) : 0;
    const uint8_t report[kReport] = {1, uint8_t(here ? flags : 0), uint8_t(ux), uint8_t(ux >> 8), uint8_t(uy), uint8_t(uy >> 8), uint8_t(p), uint8_t(p >> 8),
                                     uint8_t(here ? tx : 0), uint8_t(here ? ty : 0)};
    for (unsigned i = 0; i < kReport; ++i) out[i] = report[i];
}

// ---- from block to block ----
constexpr uint64_t kLiftMs = 40;        // no data for so long: the tip is up. ID blocks can come in the middle of a stroke and must not cut it
constexpr uint64_t kGoneMs = 500;       // no data for so long, or no pen for kLiftMs: it has left
constexpr uint64_t kStillMs = 1500;     // the very same 14 bytes for so long: no hand holds a pen that still; the controller has stopped looking
constexpr uint64_t kPalmMs = 300;       // fingers count again so long after the pen has left ...
constexpr uint64_t kIdleHoverMs = 10000;// ... or when it hovers for so long without touching: a wrong reading here must not switch touch off for good

struct Reports {
    uint8_t bytes[3][kReport];
    unsigned count = 0;
};

struct Tracker {
    Sample last;
    uint8_t block[kBlock] = {};
    bool here = false, tip = false, inverted = false, still = false, gagged = false, wasHere = false;
    bool pressed = false;                               // on the glass, whether it may draw or not
    uint64_t dataMs = 0, blockMs = 0, leftMs = 0, activeMs = 0;
    uint32_t strokes = 0, visits = 0, blocks = 0;

    void put(Reports &r, uint8_t flags, uint32_t turn)
    {
        if (r.count < 3) pack(last, flags, turn, r.bytes[r.count++]);
    }
    void leave(uint64_t ms, uint32_t turn, Reports &r)
    {
        if (here) put(r, 0, turn);
        if (here) leftMs = ms, wasHere = true;
        here = tip = false;
    }

    // One reading of the controller. mayDraw false (the screen is dark): the pen leaves, and one that was near then says nothing until it has gone.
    Kind feed(const uint8_t *p, uint64_t ms, uint32_t turn, bool mayDraw, Reports &r)
    {
        bool same = true;
        for (unsigned i = 0; i < kBlock; ++i) same = same && block[i] == p[i], block[i] = p[i];
        if (!same || !blocks) blockMs = ms, still = false;
        Sample s;
        const Kind kind = decode(p, s);
        pressed = kind == Kind::Data && !still && s.pressure > 0;
        if (kind == Kind::Data && !same) ++blocks;
        if (kind != Kind::Data || still) {
            quiet(ms, turn, kind == Kind::Away, r);
            return kind;
        }
        if (same && ms - blockMs >= kStillMs) {
            still = true;
            leave(ms, turn, r);
            return kind;
        }
        dataMs = ms;
        if (!mayDraw) gagged = true;
        if (gagged) {
            leave(ms, turn, r);
            return kind;
        }
        if (same && here) return kind;                       // nothing new
        // The second button makes the pen an eraser. macOS asks which end it is when the pen comes near and not again: so it leaves and comes back.
        if (here && s.second != inverted) leave(ms, turn, r);
        const bool touching = s.pressure > 0;
        if (!here) ++visits, activeMs = ms;
        if (touching && !tip) ++strokes;
        if (touching) activeMs = ms;
        last = s;
        inverted = s.second;
        const uint8_t flags = uint8_t(kInRange | (s.barrel ? kBarrel : 0) | (inverted ? kInvert : 0));
        if (!here && touching) put(r, flags, turn);     // near first, then down: a program must know the pen before its stroke begins
        here = true;
        tip = touching;
        put(r, uint8_t(flags | (touching ? kTip : 0)), turn);
        return kind;
    }

    // Nothing from the pen this time (away: the controller says that there is none), or the controller could not be read.
    void quiet(uint64_t ms, uint32_t turn, bool away, Reports &r)
    {
        const uint64_t since = ms - dataMs;
        if (since >= (away ? kLiftMs : kGoneMs)) {
            leave(ms, turn, r);
            gagged = false;
            return;
        }
        if (here && tip && since >= kLiftMs) {
            tip = false;
            put(r, uint8_t(kInRange | (inverted ? kInvert : 0)), turn);
        }
    }

    // The hand that draws lies on the glass as well.
    bool keepsFingersOut(uint64_t ms) const
    {
        if (here) return tip || ms - activeMs < kIdleHoverMs;
        return wasHere && ms - leftMs < kPalmMs;
    }
};

}  // namespace baldur_pen

// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// What the kernel does with frames: who has which buffer, how bright and how sharp a frame is, and from that the next exposure and lens
// position. Pure arithmetic in whole numbers. Nothing in here copies or describes a picture beyond those few sums.
#include "BaldurCameraBoard.h"

namespace {

// ---- buffers --------------------------------------------------------------------------------------------------------------------------
// Four are enough: one held by the program, the newest, the one being written and the next. The caller holds a lock around every call.
class Ring {
public:
    static constexpr int kNone = -1;

private:
    enum State : uint8_t {Free, Queued, Newest};
    State state_[kBaldurCameraSlots] = {};
    int held_ = kNone, order_[kBaldurCameraSlots] = {};             // order_: queued, oldest first
    unsigned queued_ = 0;

public:
    void clear() {*this = Ring();}

    // The next one to be written, or kNone.
    int queue()
    {
        for (int i = 0; i < kBaldurCameraSlots; ++i) {
            if (state_[i] != Free || i == held_) continue;
            state_[i] = Queued;
            order_[queued_++] = i;
            return i;
        }
        return kNone;
    }
    unsigned queued() const {return queued_;}
    int queued(unsigned n) const {return n < queued_ ? order_[n] : kNone;}

    void done(int slot)
    {
        for (unsigned i = 0; i < queued_; ++i) {
            if (order_[i] != slot) continue;
            for (--queued_; i < queued_; ++i) order_[i] = order_[i + 1];
            for (State &s : state_) if (s == Newest) s = Free;
            state_[slot] = Newest;
            return;
        }
    }

    // The camera has used up this one's address and nothing good is in it: it goes to the end of the row.
    void again(int slot)
    {
        for (unsigned i = 0; i < queued_; ++i) {
            if (order_[i] != slot) continue;
            for (; i + 1 < queued_; ++i) order_[i] = order_[i + 1];
            order_[i] = slot;
            return;
        }
    }

    int newest() const
    {
        for (int i = 0; i < kBaldurCameraSlots; ++i) if (state_[i] == Newest) return i;
        return kNone;
    }
    // The newest frame for the program, who gives the one before back. kNone: there is none, and nothing is given back.
    int hold()
    {
        const int slot = newest();
        if (slot != kNone) held_ = slot;
        return slot;
    }
    void release() {held_ = kNone;}
};

// ---- raw frames -----------------------------------------------------------------------------------------------------------------------
struct Frame {
    const uint8_t *bytes;
    uint32_t width, height, stride;
    uint8_t bayer;
};

// Four pixels that begin at a multiple of four.
inline void unpack4(const uint8_t *p, uint32_t v[4])
{
    for (unsigned i = 0; i < 4; ++i) v[i] = uint32_t(p[i]) << 2 | ((p[4] >> (2 * i)) & 3);
}

struct Light {
    uint32_t red, green, blue;                                      // means over the black level, 0 to 959
    uint32_t brightest, darkest;                                    // the green that 5 % exceed, and that 5 % do not reach
    uint32_t clipped;                                               // of 1000 pixels
    uint32_t mean() const {return (2 * red + 5 * green + blue) / 8;}
};

// Four by two pixels out of every 16 x 32, or those in columns [from, to) of 1000ths of the width.
inline Light measure(const Frame &f, uint32_t from = 0, uint32_t to = 1000)
{
    uint64_t sum[3] = {};
    uint32_t bins[64] = {}, count = 0, clipped = 0;
    // The colour at (0, 0), (1, 0), (0, 1), (1, 1) of a group.
    static const uint8_t colours[4][4] = {{0, 1, 1, 2}, {1, 0, 2, 1}, {1, 2, 0, 1}, {2, 1, 1, 0}};
    const uint8_t *colour = colours[f.bayer & 3];
    const uint32_t first = f.width / 4 * from / 1000, last = f.width / 4 * to / 1000;
    for (uint32_t y = 0; y + 1 < f.height; y += 32) {
        for (uint32_t x = first; x < last; x += 4) {
            uint32_t top[4], low[4];
            unpack4(f.bytes + uint64_t(y) * f.stride + 5 * x, top);
            unpack4(f.bytes + uint64_t(y + 1) * f.stride + 5 * x, low);
            uint32_t green = 0;
            for (unsigned i = 0; i < 8; ++i) {
                const uint32_t raw = i < 4 ? top[i] : low[i - 4], v = raw > kRawBlack ? raw - kRawBlack : 0;
                const uint8_t c = colour[(i >> 2) << 1 | (i & 1)];
                sum[c] += v;
                clipped += raw >= kRawWhite - 3;
                if (c == 1) green += v;
            }
            ++bins[green / 4 * 64 / (kRawWhite - kRawBlack + 1)];
            ++count;
        }
    }
    Light l = {};
    if (!count) return l;
    l.red = uint32_t(sum[0] / count / 2);
    l.green = uint32_t(sum[1] / count / 4);
    l.blue = uint32_t(sum[2] / count / 2);
    l.clipped = clipped * 125 / count;
    uint32_t seen = 0, low = 0, high = 63;
    for (low = 0; low < 63 && (seen += bins[low]) * 20 <= count; ++low) {}
    for (high = 63, seen = 0; high > 0 && (seen += bins[high]) * 20 <= count; --high) {}
    l.darkest = low * 15;
    l.brightest = high * 15 + 14;
    return l;
}

// How much neighbours of the same colour differ in the middle of the frame, in 1/4096 of their brightness.
inline uint32_t sharpness(const Frame &f)
{
    uint64_t change = 0, light = 0;
    const uint32_t x0 = f.width / 4 / 3, x1 = f.width / 4 * 2 / 3;
    for (uint32_t y = f.height / 3 & ~1u; y < f.height * 2 / 3; y += 16) {
        const uint8_t *line = f.bytes + uint64_t(y) * f.stride;
        const unsigned g = f.bayer == 0 || f.bayer == 3 ? 1 : 0;    // where green is on an even line
        for (uint32_t x = x0; x < x1; ++x) {
            uint32_t v[4];
            unpack4(line + 5 * x, v);
            change += v[g] > v[g + 2] ? v[g] - v[g + 2] : v[g + 2] - v[g];
            light += v[g] + v[g + 2];
        }
    }
    const uint64_t black = uint64_t(2 * kRawBlack) * (x1 - x0) * ((f.height * 2 / 3 - (f.height / 3 & ~1u) + 15) / 16);
    return light > black + 1000 ? uint32_t(change * 4096 / (light - black)) : 0;
}

// ---- exposure -------------------------------------------------------------------------------------------------------------------------
// The light is time x gain. Time comes first, in whole half periods of the mains (else lamps make bands), then gain.
class Exposure {
    uint32_t lineNs_ = 0, mostUs_ = 0, stepUs_ = 0, mostGain_ = 0;
    uint64_t light_ = 0;                                            // us x gain/256
    uint32_t us_ = 0, gain_ = 256;

    void split()
    {
        const uint64_t least = 256 * 60, most = uint64_t(mostUs_) * mostGain_;
        light_ = light_ < least ? least : light_ > most ? most : light_;
        uint64_t us = light_ / 256;
        if (us > mostUs_) us = mostUs_;
        if (stepUs_ && us >= stepUs_) us -= us % stepUs_;
        us_ = uint32_t(us);
        gain_ = uint32_t(light_ / us_);
        if (gain_ < 256) gain_ = 256;
        if (gain_ > mostGain_) gain_ = mostGain_;
    }

public:
    static constexpr uint32_t kTarget = 150;                        // of 959: a mid grey after the tone curve

    void begin(const Board &b, uint32_t mains)
    {
        lineNs_ = uint32_t(100000000000ull / (uint32_t(b.fps100) * b.frameLines));
        mostUs_ = uint32_t(uint64_t(b.frameLines - b.exposureSpare) * lineNs_ / 1000);
        stepUs_ = mains ? 500000 / mains : 0;
        if (stepUs_) mostUs_ -= mostUs_ % stepUs_;
        mostGain_ = uint32_t(b.gainMost) * 256 / b.gainUnit;
        light_ = 20000ull * 1024;                                   // a room in the evening: 20 ms, 4x
        split();
    }
    uint32_t us() const {return us_;}
    uint32_t gain() const {return gain_;}
    uint32_t lines() const {return uint32_t((uint64_t(us_) * 1000 + lineNs_ / 2) / lineNs_);}

    // True: there is something new for the sensor.
    bool next(const Light &l)
    {
        const uint32_t mean = l.mean() ? l.mean() : 1;
        uint32_t ratio = kTarget * 1024 / mean;                     // 1024: leave it
        if (l.clipped > 60 && ratio > 1024) ratio = 1024;           // a window in the picture: no more light, though the room is dark
        if (l.clipped > 200 && ratio > 820) ratio = 820;
        if (ratio > 900 && ratio < 1160) return false;
        if (ratio > 6144) ratio = 6144;
        if (ratio < 256) ratio = 256;
        ratio = ratio > 1024 ? 1024 + (ratio - 1024) * 5 / 8 : 1024 - (1024 - ratio) * 3 / 4;
        const uint32_t us = us_, gain = gain_;
        light_ = light_ * ratio / 1024;
        split();
        return us != us_ || gain != gain_;
    }
};

// ---- focus ----------------------------------------------------------------------------------------------------------------------------
// Goes through the lens' range once, takes the sharpest place, and looks again when the picture has changed for good.
class Focus {
public:
    enum : uint16_t {First = 128, Last = 1023, Coarse = 64, Fine = 32, Rest = 256};

private:
    enum State : uint8_t {Settle, Sweep, Near, Hold} state_ = Settle;
    uint32_t frames_ = 0, best_ = 0, worst_ = ~0u, held_ = 0, changed_ = 0;
    uint16_t at_ = Rest, bestAt_ = Rest, end_ = Last;

    uint16_t go(State state, uint16_t at)
    {
        state_ = state;
        frames_ = 0;
        return at_ = at;
    }

public:
    // One per frame. steady: the exposure does not change now. Returns where the lens has to go, or 0 to leave it.
    uint16_t next(uint32_t sharp, bool steady)
    {
        ++frames_;
        switch (state_) {
        case Settle:
            if ((!steady || frames_ < 8) && frames_ < 60) return 0;
            best_ = 0;
            worst_ = ~0u;
            end_ = Last;
            return go(Sweep, First);
        case Sweep:
        case Near:
            if (frames_ < 3) return 0;                              // the lens moves, then a frame is exposed with it at rest
            if (sharp > best_) {
                best_ = sharp;
                bestAt_ = at_;
            }
            if (sharp < worst_) worst_ = sharp;
            {
                const uint32_t to = at_ + (state_ == Sweep ? Coarse : Fine);
                if (to <= end_) return go(state_, uint16_t(to));
            }
            if (state_ == Near) return go(Hold, bestAt_);
            if (best_ < worst_ + worst_ / 8) return go(Hold, bestAt_ = Rest);  // nothing to focus on
            end_ = uint16_t(bestAt_ + Fine > Last ? Last : bestAt_ + Fine);
            return go(Near, uint16_t(bestAt_ > First + Fine ? bestAt_ - Fine : First));
        case Hold:
            if (frames_ == 6) held_ = sharp;
            if (frames_ < 90 || frames_ % 8) return 0;
            changed_ = sharp > held_ + held_ / 2 || sharp < held_ - held_ / 3 ? changed_ + 1 : 0;
            if (changed_ < 4) return 0;
            changed_ = 0;
            state_ = Settle;
            frames_ = 0;
            return 0;
        }
        return 0;
    }
    // Whether next() will use the frame's sharpness, which costs a millisecond.
    bool wants() const {return state_ == Hold ? frames_ == 5 || !((frames_ + 1) % 8) : state_ != Settle && frames_ >= 2;}
    bool holds() const {return state_ == Hold;}
    uint16_t at() const {return at_;}
};

}  // namespace

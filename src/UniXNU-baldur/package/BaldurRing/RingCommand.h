// SPDX-License-Identifier: BSD-2-Clause-Patent
// The two commands the ring's processor is given. Plain data in, bytes out; no kernel calls.
//
//   "fades": every LED in one colour, brightness in steps: each lasts so many milliseconds and goes evenly from one level to another; after the
//            last comes the first again. One step from a level to itself is a steady light.
//      00 80 01 01 07 00 00 01   01 00 00 00   01 <LEDs> <steps> 00 x6   <LED numbers>   then for each step: ms (2, high byte first) from to R G B
//   "colours": up to nine colours, either laid around the ring, which turns, or all LEDs in one of them after another.
//      00 80 00 01 04 00 00 <way> 00 00   <pace, 2>   <time, 2>   <one after another?>   <LEDs> 01 <colours> 00 00 00   then R G B for each
//      turning: pace 0x0040, time = one turn in ms.   one after another: pace = the fade in ms, time 0x0666.
//      No field for the brightness: the colours carry it.
#pragma once
#include "RingHw.h"

namespace baldur_ring {

struct Colour {uint8_t r, g, b;};
constexpr Colour colourOf(uint32_t rgb) {return {uint8_t(rgb >> 16), uint8_t(rgb >> 8), uint8_t(rgb)};}
struct Fade {uint16_t ms; uint8_t from, to;};

constexpr unsigned kMostFades = 4, kMostColours = 9, kLeastMs = 100;

class Command {
public:
    static constexpr unsigned kMost = 21 + kLeds + kMostFades * 7;
    static_assert(kMost >= 21 + kMostColours * 3);

    uint8_t bytes[kMost] = {};
    unsigned length = 0;
    CurrentStep current = currentFor(kCap);

    bool fades(Colour colour, const Fade *steps, unsigned count)
    {
        length = 0;
        if (!steps || !count || count > kMostFades) return false;
        for (unsigned i = 0; i < count; ++i)
            if (steps[i].ms < kLeastMs) return false;
        const uint8_t head[] = {0x00, 0x80, 0x01, 0x01, 0x07, 0x00, 0x00, 0x01, 0x01, 0, 0, 0, 0x01, kLeds, uint8_t(count), 0, 0, 0, 0, 0, 0};
        for (uint8_t b : head) add(b);
        for (unsigned led = 0; led < kLeds; ++led) add(uint8_t(led));
        for (unsigned i = 0; i < count; ++i) {
            add16(steps[i].ms);
            add(steps[i].from);
            add(steps[i].to);
            add(colour, 255);
        }
        return true;
    }
    bool turning(uint16_t ms, const uint32_t *colours, unsigned count, uint8_t level) {return ring(2, 0x40, ms, ms, 0, colours, count, level);}
    bool changing(uint16_t ms, const uint32_t *colours, unsigned count, uint8_t level) {return ring(1, ms, 0x666, ms, 1, colours, count, level);}

    bool same(const Command &other) const
    {
        if (length != other.length || current.code != other.current.code) return false;
        for (unsigned i = 0; i < length; ++i)
            if (bytes[i] != other.bytes[i]) return false;
        return true;
    }

private:
    void add(uint8_t byte) {bytes[length++] = byte;}
    void add16(uint16_t word) {add(uint8_t(word >> 8)), add(uint8_t(word));}
    // Rounded up, so that a colour that is on does not lose its weakest part.
    void add(Colour c, uint8_t level)
    {
        const uint8_t parts[] = {c.r, c.g, c.b};
        for (uint8_t part : parts) add(uint8_t((part * level + 254) / 255));
    }
    bool ring(uint8_t way, uint16_t pace, uint16_t time, uint16_t ms, uint8_t oneAfterAnother, const uint32_t *colours, unsigned count, uint8_t level)
    {
        length = 0;
        if (!colours || !count || count > kMostColours || ms < kLeastMs) return false;
        const uint8_t head[] = {0x00, 0x80, 0x00, 0x01, 0x04, 0x00, 0x00, way, 0, 0};
        for (uint8_t b : head) add(b);
        add16(pace);
        add16(time);
        add(oneAfterAnother);
        add(kLeds);
        add(1);
        add(uint8_t(count));
        for (unsigned i = 0; i < 3; ++i) add(0);
        for (unsigned i = 0; i < count; ++i) add(colourOf(colours[i]), level);
        return true;
    }
};

}  // namespace baldur_ring

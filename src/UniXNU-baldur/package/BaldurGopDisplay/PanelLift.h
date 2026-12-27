// SPDX-License-Identifier: BSD-2-Clause-Patent
// The picture lifted above the on-screen keyboard (docs/baldur-keyboard.md): what is where on the glass, when, what has to be drawn, and whose a
// finger is. PanelTurn.cpp draws it, BaldurTouch.cpp asks for the fingers. No kernel headers: tests/panel_lift.cpp.
//
// Rows are rows of macOS's landscape picture, `height` of them, from the top. On the glass:
//   rows 0 .. height - keys - 1          the picture's rows shift .. shift + height - keys - 1
//   rows height - keys .. height - 1     the keyboard's rows 0 .. keys - 1
// A row of the picture is a column of the panel: both parts are ordinary Jobs of PanelTurn.h with another beginning and another height. At rest
// both numbers are multiples of 16, so that every address stays a multiple of 64 bytes, which the GPU's 2D engine wants. While the picture moves
// they are multiples of 4 and only the processors draw: steps of 16 rows, a millimetre each, can be seen where the way ends slowly.
#pragma once
#include "PanelLiftMessage.h"
#include "PanelTurn.h"

namespace baldur_lift {

constexpr uint32_t kStep = kBaldurLiftStep;
constexpr uint32_t kFine = 4;                               // rows, while it moves
constexpr uint32_t kMostRows = 960;                         // of a keyboard
constexpr uint32_t kBands = kMostRows / kStep;
constexpr uint32_t kMs = 200;                               // of the animation: the keyboard has always taken that long to slide in
static_assert(kStep == baldur_turn::kTile, "a band of the turn is a step of the lift");

// How high a keyboard may be: half of the picture stays.
constexpr uint32_t most(uint32_t height)
{
    const uint32_t half = height / 2 / kStep * kStep;
    return half < kMostRows ? half : kMostRows;
}

struct View {
    uint32_t keys, shift;                                   // shift <= keys
    constexpr bool operator==(const View &o) const { return keys == o.keys && shift == o.shift; }
    constexpr bool operator!=(const View &o) const { return !(*this == o); }
};

// ---- the two parts --------------------------------------------------------------------------------------------------------------------------

// all: the whole picture onto the whole panel.
constexpr uint32_t pictureColumn(const baldur_turn::Job &all, View v) { return all.turn == 270 ? v.keys : 0; }      // of the panel, where the picture begins
inline baldur_turn::Job pictureJob(const baldur_turn::Job &all, View v)
{
    baldur_turn::Job j = all;
    j.picture += uint64_t(v.shift) * all.pictureStride;
    j.panel += uint64_t(pictureColumn(all, v)) * 4;
    j.height -= v.keys;
    return j;
}
// Rows first .. end - 1 of the keyboard, end <= v.keys.
inline baldur_turn::Job keysJob(const baldur_turn::Job &all, View v, const uint8_t *layer, uint64_t layerStride, uint32_t first, uint32_t end)
{
    baldur_turn::Job j = all;
    j.picture = layer + uint64_t(first) * layerStride;
    j.pictureStride = layerStride;
    j.panel += uint64_t(all.turn == 90 ? all.height - v.keys + first : v.keys - end) * 4;
    j.height = end - first;
    return j;
}

// ---- the animation -------------------------------------------------------------------------------------------------------------------------

// Fast at first, slow at the end: 1 - (1 - t)^3, in 1/65536.
constexpr uint32_t eased(uint64_t ns)
{
    constexpr uint64_t all = uint64_t(kMs) * 1000000;
    if (ns >= all) return 65536;
    const uint64_t left = 65536 - ns * 65536 / all;
    return uint32_t(65536 - (left * left * left >> 32));
}
// The nearest multiple of kFine on the way. shift <= keys at both ends means shift <= keys all the way.
constexpr uint32_t between(uint32_t from, uint32_t to, uint32_t part)
{
    const int64_t at = int64_t(from) * 65536 + (int64_t(to) - int64_t(from)) * part;
    return uint32_t((at + int64_t(kFine) * 32768) / (int64_t(kFine) * 65536)) * kFine;
}

struct Motion {
    View from, to;
    uint64_t began;                                         // ns
    bool moving;

    View at(uint64_t now) const
    {
        if (!moving) return to;
        const uint32_t part = eased(now > began ? now - began : 0);
        return {between(from.keys, to.keys, part), between(from.shift, to.shift, part)};
    }
    bool over(uint64_t now) const { return !moving || (now > began && now - began >= uint64_t(kMs) * 1000000); }
    // rows: of the keyboard as it is now; no more than that can be shown of it.
    void start(View where, uint64_t now, uint32_t rows, bool jump)
    {
        from = at(now);
        if (from.keys > rows) from.keys = rows;
        if (from.shift > from.keys) from.shift = from.keys;
        to = where, began = now, moving = !jump && from != to;
    }
    void finish() { moving = false; }
};

// ---- what has changed ----------------------------------------------------------------------------------------------------------------------

// When each band of the keyboard was changed last: numbers that only grow.
struct Bands {
    uint32_t changed[kBands], now;
    void mark(uint32_t first, uint32_t rows)
    {
        ++now;
        for (uint32_t b = first / kStep; b < kBands && b * kStep < first + rows; ++b) changed[b] = now;
    }
    void all() { mark(0, kMostRows); }
};

// What the panel's buffers hold of the keyboard: three, and the boot loader's.
struct Buffers {
    struct One {const uint8_t *panel; uint32_t keys, turn, has; bool known;} one[4];

    void forget() { for (One &b : one) b.known = false; }
    void forget(const uint8_t *panel) { for (One &b : one) if (b.panel == panel) b.known = false; }

    // The rows of the keyboard to be written into this buffer so that it shows `keys` of them as they are now; it is taken to be done.
    struct Rows {uint32_t first, end;};
    Rows draw(const uint8_t *panel, uint32_t turn, uint32_t keys, const Bands &bands)
    {
        One *b = nullptr;
        for (One &o : one) if (o.panel == panel) b = &o;
        if (!b) for (One &o : one) if (!b && !o.panel) b = &o;
        if (!b) return {0, keys};                           // a fifth: not expected, always all
        const bool whole = !b->known || b->panel != panel || b->keys != keys || b->turn != turn;
        Rows r = {whole ? 0 : keys, whole ? keys : 0};
        for (uint32_t i = 0; !whole && i * kStep < keys; ++i) {
            if (bands.changed[i] <= b->has) continue;
            if (r.first > i * kStep) r.first = i * kStep;
            r.end = (i + 1) * kStep < keys ? (i + 1) * kStep : keys;
        }
        *b = {panel, keys, turn, bands.now, keys != 0};
        return r.first < r.end ? r : Rows{0, 0};
    }
};

// ---- what comes from the keyboard ----------------------------------------------------------------------------------------------------------

// have: how high the keyboard is that the kernel has already, 0: none. bytes: what follows the header.
constexpr bool good(const BaldurLiftMessage &m, uint32_t width, uint32_t height, uint32_t have, uint64_t bytes)
{
    if (m.magic != kBaldurLiftMagic || !width || !height || m.width != width || m.height != height || (m.flags & ~uint32_t(kBaldurLiftJump))) return false;
    if (!m.keys) return !m.first && !m.rows && !m.shift && !bytes;
    if ((m.keys | m.first | m.rows | m.shift) % kStep || m.keys > most(height) || m.shift > m.keys) return false;
    if (m.first > m.keys || m.rows > m.keys - m.first || bytes != uint64_t(m.rows) * width * 4) return false;
    return m.keys == have || (!m.first && m.rows == m.keys);
}

// ---- whose a finger is --------------------------------------------------------------------------------------------------------------------

// keys: rows at the lower edge that belong to the keyboard, from the moment it is asked for; shift: how far the picture on the glass is up.
struct Zone {uint32_t keys, shift;};
constexpr uint32_t packed(Zone z) { return z.keys << 16 | z.shift; }
constexpr Zone unpacked(uint32_t v) { return {v >> 16, v & 0xffff}; }

// Decided where the finger lands, and kept until it is lifted.
struct Fingers {
    static constexpr unsigned kIds = 32;
    struct One {bool down, keys; uint32_t shift;} one[kIds];

    // True: the keyboard's, y stays a row of the glass. False: macOS's, y becomes a row of its picture.
    bool place(unsigned id, int32_t &y, uint32_t height, Zone z)
    {
        if (id >= kIds) return false;
        One &f = one[id];
        if (!f.down) f = {true, z.keys && y >= int32_t(height) - int32_t(z.keys), z.shift};
        if (f.keys) return true;
        y += int32_t(f.shift);
        if (y > int32_t(height) - 1) y = int32_t(height) - 1;
        return false;
    }
    // After a frame: seen[id] for the first n ids.
    void frame(const bool *seen, unsigned n) { for (unsigned i = 0; i < kIds; ++i) if (i >= n || !seen[i]) one[i].down = false; }
};

// What the fingers on the keyboard do, until baldur-osk has read it. A report says how all of them are, so that one in which nobody came or went takes
// the place of the one before, and nothing that is lost here leaves a key pressed.
struct Reports {
    static constexpr uint32_t kRoom = 32, kBytes = kBaldurLiftReport;
    uint8_t at[kRoom][kBytes];
    uint32_t first, count;

    void add(const uint8_t *report)
    {
        if (count) {
            uint8_t *last = at[(first + count - 1) % kRoom];
            bool same = last[0] == report[0];
            for (uint32_t i = 1; i < kBytes; i += 6) same = same && last[i] == report[i] && last[i + 1] == report[i + 1];
            if (same) {
                __builtin_memcpy(last, report, kBytes);
                return;
            }
        }
        if (count == kRoom) first = (first + 1) % kRoom, --count;
        __builtin_memcpy(at[(first + count++) % kRoom], report, kBytes);
    }
    bool take(uint8_t *report)
    {
        if (!count) return false;
        __builtin_memcpy(report, at[first], kBytes);
        __builtin_memset(at[first], 0, kBytes);             // where fingers were on a keyboard does not stay in memory
        first = (first + 1) % kRoom, --count;
        return true;
    }
    void clear() { *this = {}; }
};

}  // namespace baldur_lift

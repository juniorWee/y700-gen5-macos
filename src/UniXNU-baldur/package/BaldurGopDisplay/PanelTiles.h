// SPDX-License-Identifier: BSD-2-Clause-Patent
// Turning only what has changed (baldur-turn-diff=1). WindowServer does not say what a new picture changes (macOS 27.3 never calls
// IOMobileFramebufferSwapDirtyRegion), so every 16 x 16 tile of it is compared with what the panel buffer it goes to was last given: not with the
// pixels themselves, the panel's memory is slow to read, but with a 64-bit signature of the tile kept for each of the three buffers. Tiles that
// are the same are not written. The picture is still read completely; what is saved is the turning and the writes.
// Nothing here knows IOKit: tests/panel_tiles.cpp.
#pragma once
#include "PanelTurn.h"

namespace baldur_turn {

namespace tiles_detail {
constexpr uint64_t mix(uint64_t v)                                  // splitmix64
{
    v += 0x9e3779b97f4a7c15ull;
    v = (v ^ (v >> 30)) * 0xbf58476d1ce4e5b9ull;
    v = (v ^ (v >> 27)) * 0x94d049bb133111ebull;
    return v ^ (v >> 31);
}
struct Keys {
    alignas(16) uint64_t word[kTile * 8];                           // one for every eight bytes of a tile
    constexpr Keys() : word()
    {
        for (uint32_t i = 0; i < kTile * 8; ++i) word[i] = mix(i * 0x632be59bd9b4e019ull + 0xb41d0b41ull);
    }
};
inline constexpr Keys kKeys;
inline uint64_t fold(uint64_t a, uint64_t b)
{
    const unsigned __int128 p = static_cast<unsigned __int128>(a) * b;
    return static_cast<uint64_t>(p) ^ static_cast<uint64_t>(p >> 64);
}
}  // namespace tiles_detail

// Of a whole tile: 16 rows of 64 bytes. The sums are those of XXH3's long inputs (Yann Collet, BSD-2-Clause): the product of the two halves of
// every word under its own key, and the word itself, so that a word whose half meets its key is not lost. Never 0, which stands for "not known".
inline uint64_t signature(const uint8_t *in, uint64_t stride)
{
    using namespace tiles_detail;
    uint64_t sum[8] = {0xc2b2ae35ull, 0x9e3779b185ebca87ull, 0xc2b2ae3d27d4eb4full, 0x165667b19e3779f9ull,
                       0x85ebca77c2b2ae63ull, 0x85ebca77ull, 0x27d4eb2f165667c5ull, 0x9e3779b1ull};
#if defined(__ARM_NEON)
    uint64x2_t s[4] = {vld1q_u64(sum), vld1q_u64(sum + 2), vld1q_u64(sum + 4), vld1q_u64(sum + 6)};
    const uint64_t *key = kKeys.word;
    for (uint32_t r = 0; r < kTile; ++r, in += stride, key += 8)
        for (uint32_t c = 0; c < 4; ++c) {
            const uint64x2_t v = vreinterpretq_u64_u8(vld1q_u8(in + c * 16)), x = veorq_u64(v, vld1q_u64(key + c * 2));
            s[c] = vmlal_u32(vaddq_u64(s[c], vextq_u64(v, v, 1)), vmovn_u64(x), vshrn_n_u64(x, 32));
        }
    for (uint32_t c = 0; c < 4; ++c) vst1q_u64(sum + c * 2, s[c]);
#else
    for (uint32_t r = 0; r < kTile; ++r, in += stride)
        for (uint32_t c = 0; c < 8; ++c) {
            uint64_t v, x;
            __builtin_memcpy(&v, in + c * 8, 8);
            x = v ^ kKeys.word[r * 8 + c];
            sum[c ^ 1] += v;
            sum[c] += uint64_t(uint32_t(x)) * (x >> 32);
        }
#endif
    uint64_t h = 0x27d4eb2f165667c5ull;
    for (uint32_t c = 0; c < 8; ++c) h = fold(h ^ sum[c], 0x9fb21c651e98df25ull) + kKeys.word[c];
    h ^= h >> 32;
    return h ? h : 1;
}

// Of a tile at the picture's edge that has fewer rows or columns.
inline uint64_t signature(const uint8_t *in, uint64_t stride, uint32_t rows, uint32_t columns)
{
    if (rows == kTile && columns == kTile) return signature(in, stride);
    alignas(16) uint8_t whole[kTile * 64] = {};
    for (uint32_t r = 0; r < rows; ++r) __builtin_memcpy(whole + r * 64, in + uint64_t(r) * stride, columns * 4);
    return signature(whole, 64) ^ (uint64_t(rows) << 32 | columns) * 0x9e3779b97f4a7c15ull;
}

inline uint32_t tilesAcross(const Job &j) { return (j.width + kTile - 1) / kTile; }
inline uint32_t tileCount(const Job &j) { return tilesAcross(j) * bands(j); }

// Band `index` against what its buffer holds. known: tileCount signatures, brought up to date. Returns the number of tiles written.
inline uint32_t tileBand(const Job &j, uint32_t index, uint64_t *known)
{
    const uint32_t y0 = index * kTile, rows = j.height - y0 < kTile ? j.height - y0 : kTile;
    const uint32_t panelX = j.turn == 90 ? y0 : j.height - y0 - rows;
    const uint8_t *in = j.picture + uint64_t(y0) * j.pictureStride;
    uint64_t *at = known + uint64_t(index) * tilesAcross(j);
    uint32_t written = 0;
    for (uint32_t x0 = 0; x0 < j.width; x0 += kTile, ++at) {
        const uint32_t columns = j.width - x0 < kTile ? j.width - x0 : kTile;
        const uint64_t now = signature(in + uint64_t(x0) * 4, j.pictureStride, rows, columns);
        if (*at == now) continue;
        turnTile(j, in, x0, rows, columns, panelX);
        *at = now;
        ++written;
    }
    return written;
}

// Where a pixel of the picture is on the panel.
inline const volatile uint32_t *onPanelAt(const Job &j, uint32_t x, uint32_t y)
{
    const uint64_t px = j.turn == 90 ? y : j.height - 1 - y, py = j.turn == 90 ? j.width - 1 - x : x;
    return reinterpret_cast<const volatile uint32_t *>(j.panel + py * j.panelStride + px * 4);
}

// Whether the panel shows the picture at `count` places: the four corners, then places that follow from the seed. The panel's memory is slow to
// read: a handful, not all. bad: the first place that differs. fetch: makes sure that the picture is read from memory there.
struct Difference {uint32_t x, y, picture, panel;};
template <typename Fetch>
inline bool shows(const Job &j, uint32_t seed, uint32_t count, Difference &bad, Fetch fetch)
{
    uint64_t state = seed;
    for (uint32_t i = 0; i < count; ++i) {
        state = tiles_detail::mix(state);
        const uint32_t x = i < 4 ? (i & 1 ? j.width - 1 : 0) : uint32_t(state) % j.width;
        const uint32_t y = i < 4 ? (i & 2 ? j.height - 1 : 0) : uint32_t(state >> 32) % j.height;
        const uint8_t *from = j.picture + uint64_t(y) * j.pictureStride + uint64_t(x) * 4;
        fetch(from);
        const uint32_t want = *reinterpret_cast<const volatile uint32_t *>(from);
        const uint32_t have = *onPanelAt(j, x, y);
        if (want == have) continue;
        bad = {x, y, want, have};
        return false;
    }
    return true;
}

// What is known of the panel's buffers, and whether comparing is worth it. Keeps signatures of up to three buffers, told apart by their address.
// A buffer whose signatures are not known is drawn completely (they are all 0), and so is one that has not been for kWhole pictures: whatever else
// may have written into it does not stay. While most of every picture changes (a scrolled window that fills the screen, a video) the comparing
// itself is left out for kRest pictures.
struct Buffers {
    static constexpr uint32_t kCount = 3, kWhole = 512, kRest = 48;
    struct One {const uint8_t *panel; bool known; uint32_t since;} one[kCount];
    uint32_t turn, width, height;
    uint64_t panelStride;
    uint32_t rest;                  // pictures still to be drawn without comparing

    void forget() { for (One &b : one) b.known = false; }
    void forget(const uint8_t *panel) { for (One &b : one) if (b.panel == panel) b.known = false; }

    // Before a picture. Returns the buffer's number, or kCount: draw it completely and compare nothing. fresh: set the signatures to 0 first.
    uint32_t begin(const Job &j, bool &fresh)
    {
        fresh = false;
        if (j.large) return kCount;                                 // a tile of that depends on its neighbours
        if (j.turn != turn || j.width != width || j.height != height || j.panelStride != panelStride) {
            forget();
            turn = j.turn, width = j.width, height = j.height, panelStride = j.panelStride;
            rest = 0;
        }
        uint32_t at = 0;
        while (at < kCount && one[at].panel != j.panel) ++at;
        if (at == kCount) {
            for (at = 0; at < kCount && one[at].panel; ++at) {}
            if (at == kCount) return kCount;                        // a fourth: not expected
            one[at] = {j.panel, false, 0};
        }
        if (rest) {
            --rest;
            one[at].known = false;
            return kCount;
        }
        fresh = !one[at].known || one[at].since >= kWhole;
        one[at].known = false;                                      // until end(): a picture that is broken off leaves nothing known
        return at;
    }

    // After it. written: of tileCount tiles.
    void end(uint32_t at, bool fresh, uint32_t written, uint32_t tiles)
    {
        if (at >= kCount) return;
        one[at].known = true;
        one[at].since = fresh ? 0 : one[at].since + 1;
        if (!fresh && written > tiles / 4 * 3) rest = kRest;
    }
};

}  // namespace baldur_turn

// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// A picture of another size on the monitor: every pixel is mixed from the four around its place (bilinear), 32-bit pixels, NEON.
// "Looks like 2560x1440" on a 4K monitor is a picture of 5120x2880 made smaller by a third; nearest pixels would drop every fourth row and column
// of the letters. Good from half to four times the size. 5120x2880 to 3840x2160: 8.6 ms on an M3 (tests/run.sh -t measures the host).
#include <arm_neon.h>
#include <stdint.h>

namespace {

struct FitTables {                                                  // memory from the caller, for one pair of widths
    static constexpr uint32_t kMost = 8192;                         // widest picture either way
    uint32_t from, to;
    uint32_t at[kMost];                                             // left pixel of the pair
    uint8_t right[kMost + 1][4], left[kMost + 1][4];                // weights of 128, once for each colour
    uint32_t row[kMost + 4];
};

// Where output pixel i of n lies in m input pixels, in 128ths, measured from pixel centre to pixel centre.
inline uint32_t fitPlace(uint32_t i, uint32_t n, uint32_t m)
{
    const int64_t at = (int64_t(2 * uint64_t(i) + 1) * m * 128) / (2 * int64_t(n)) - 64, most = int64_t(m - 1) * 128;
    return uint32_t(at < 0 ? 0 : at > most ? most : at);
}
inline void fitWidths(FitTables &t, uint32_t from, uint32_t to)
{
    if (t.from == from && t.to == to) return;
    for (uint32_t i = 0; i < to; ++i) {
        const uint32_t place = fitPlace(i, to, from);
        uint32_t at = place >> 7, part = place & 127;
        if (at + 1 >= from && from > 1) at = from - 2, part = 128;  // the last pair, so that nothing right of the row is read
        t.at[i] = at;
        for (unsigned c = 0; c < 4; ++c) t.right[i][c] = uint8_t(part), t.left[i][c] = uint8_t(128 - part);
    }
    t.from = from;
    t.to = to;
}
// from, to: the first pixel of each; strides in bytes. False: sizes this cannot do. going: looked at once a row, null or false stops.
inline bool fitPicture(FitTables &t, uint8_t *to, uint64_t toStride, uint32_t toW, uint32_t toH, const uint8_t *from, uint64_t fromStride, uint32_t fromW, uint32_t fromH,
                       const bool *going)
{
    if (fromW < 2 || fromH < 1 || toW < 1 || toH < 1 || fromW > FitTables::kMost || toW > FitTables::kMost) return false;
    fitWidths(t, fromW, toW);
    uint8_t *const row = reinterpret_cast<uint8_t *>(t.row);
    for (uint32_t y = 0; y < toH && (!going || *static_cast<const volatile bool *>(going)); ++y) {
        const uint32_t place = fitPlace(y, toH, fromH), part = place & 127;
        const uint8_t *a = from + (place >> 7) * fromStride, *b = part ? a + fromStride : a;
        const uint8x16_t wb = vdupq_n_u8(uint8_t(part)), wa = vdupq_n_u8(uint8_t(128 - part));
        const uint32_t bytes = fromW * 4;
        uint32_t x = 0;
        for (; x + 16 <= bytes; x += 16) {
            const uint8x16_t p = vld1q_u8(a + x), q = vld1q_u8(b + x);
            const uint16x8_t low = vmlal_u8(vmull_u8(vget_low_u8(p), vget_low_u8(wa)), vget_low_u8(q), vget_low_u8(wb));
            const uint16x8_t high = vmlal_high_u8(vmull_high_u8(p, wa), q, wb);
            vst1q_u8(row + x, vrshrn_high_n_u16(vrshrn_n_u16(low, 7), high, 7));
        }
        for (; x < bytes; ++x) row[x] = uint8_t((a[x] * (128 - part) + b[x] * part + 64) >> 7);
        uint8_t *out = to + y * toStride;
        uint32_t i = 0;
        for (; i + 4 <= toW; i += 4) {
            const uint32x4_t p = vreinterpretq_u32_u8(vcombine_u8(vld1_u8(row + 4 * t.at[i]), vld1_u8(row + 4 * t.at[i + 1])));
            const uint32x4_t q = vreinterpretq_u32_u8(vcombine_u8(vld1_u8(row + 4 * t.at[i + 2]), vld1_u8(row + 4 * t.at[i + 3])));
            const uint8x16_t l = vreinterpretq_u8_u32(vuzp1q_u32(p, q)), r = vreinterpretq_u8_u32(vuzp2q_u32(p, q));
            const uint8x16_t wl = vld1q_u8(t.left[i]), wr = vld1q_u8(t.right[i]);
            const uint16x8_t low = vmlal_u8(vmull_u8(vget_low_u8(l), vget_low_u8(wl)), vget_low_u8(r), vget_low_u8(wr));
            const uint16x8_t high = vmlal_high_u8(vmull_high_u8(l, wl), r, wr);
            vst1q_u8(out + 4 * i, vrshrn_high_n_u16(vrshrn_n_u16(low, 7), high, 7));
        }
        for (; i < toW; ++i)
            for (unsigned c = 0; c < 4; ++c) out[4 * i + c] = uint8_t((row[4 * t.at[i] + c] * t.left[i][c] + row[4 * t.at[i] + 4 + c] * t.right[i][c] + 64) >> 7);
    }
    return true;
}

}  // namespace

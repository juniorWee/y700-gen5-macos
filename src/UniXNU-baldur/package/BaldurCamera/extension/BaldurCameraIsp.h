// SPDX-License-Identifier: BSD-2-Clause-Patent
// From a sensor's raw frame to a picture: four neighbouring pixels (red, two greens, blue) become one coloured one, corners are lifted to the
// middle's brightness, white is made white, colours are mixed to the standard's, brightness gets its curve, noise is averaged over time.
// Plain C with a few NEON loads; the rows can be split over processors. Written for this driver; the steps are everybody's.
#ifndef BALDUR_CAMERA_ISP_H
#define BALDUR_CAMERA_ISP_H
#include <arm_neon.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum { kIspGrid = 17, kIspColours = 4, kIspTone = 4096, kIspMargin = 16 };    // margin: bytes that may be read behind a frame

typedef struct {
    float white[2];                                      // gains of red and blue in daylight indoors, where a stream begins
    float matrix[kIspColours][9];                        // from the sensor's to the standard's colours, for warm to cold light
    uint8_t shade[3][kIspGrid * kIspGrid];               // red, green, blue: 32 is a gain of 1, 0 as well; corner to corner of the frame
} IspTuning;

typedef struct {
    const uint8_t *raw;
    uint32_t width, height, stride, black;
    int bayer;                                           // 0 RGGB, 1 GRBG, 2 GBRG, 3 BGGR
    int half;                                            // 1: turn by 180 degrees
    int plain;                                           // 1: a test pattern, no correction
    float gain;                                          // the sensor's
} IspIn;

typedef struct {
    uint8_t *plane[2];                                   // brightness and colour differences (420v, BT.709), or BGRA in the first
    size_t stride[2];
    uint32_t width, height;                              // even
    int bgra;
} IspOut;

typedef struct {
    float white[2], digital;                             // now
    int begun;
    uint8_t *before;                                     // the last picture, as 420v without gaps; owned
    uint32_t beforeWidth, beforeHeight;
    int beforeGood;
} IspState;

typedef struct {
    IspIn in;
    IspOut out;
    IspState *state;
    uint32_t bin, columns, rows;                         // 2 or 4 raw pixels are one; how many there are
    float scale, left, top;                              // output pixel to binned pixel
    float gain[3], matrix[9];
    float shade[3][kIspGrid * kIspGrid];
    uint16_t tone[kIspTone];                             // 64 is one step of 8 bits
    int least, slope;                                    // of the noise filter, 256: the new picture alone
    int filter;
} IspJob;

static inline float ispMix(float a, float b, float t) {return a + (b - a) * t;}
static inline float ispClamp(float v, float low, float high) {return v < low ? low : v > high ? high : v;}

// ---- raw ------------------------------------------------------------------------------------------------------------------------------
// One line of groups of four: 12 bit values with the black level still in them. Reads up to 6 bytes behind the line.
static void ispHalfRow(const IspIn *in, uint32_t row, uint16_t *restrict red, uint16_t *restrict green, uint16_t *restrict blue)
{
    static const uint8_t high[16] = {0, 1, 2, 3, 5, 6, 7, 8, 4, 4, 4, 4, 9, 9, 9, 9};
    static const int8_t shift[8] = {0, -2, -4, -6, 0, -2, -4, -6};
    const uint8x16_t order = vld1q_u8(high);
    const int8x8_t down = vld1_s8(shift);
    const uint8_t *top = in->raw + (size_t)in->stride * 2 * row, *low = top + in->stride;
    const uint32_t count = in->width / 8;
    // Where red is: line and column in the group. Blue is opposite.
    const int redLine = in->bayer >> 1, redColumn = in->bayer & 1;
    const uint8_t *redRow = redLine ? low : top, *blueRow = redLine ? top : low;
    for (uint32_t i = 0; i < count; ++i, redRow += 10, blueRow += 10) {
        const uint8x16_t a = vqtbl1q_u8(vld1q_u8(redRow), order), b = vqtbl1q_u8(vld1q_u8(blueRow), order);
        const uint8x8_t three = vdup_n_u8(3);
        const uint16x8_t x = vorrq_u16(vshll_n_u8(vget_low_u8(a), 2), vmovl_u8(vand_u8(vshl_u8(vget_high_u8(a), down), three)));
        const uint16x8_t y = vorrq_u16(vshll_n_u8(vget_low_u8(b), 2), vmovl_u8(vand_u8(vshl_u8(vget_high_u8(b), down), three)));
        const uint16x4_t x0 = vget_low_u16(vuzp1q_u16(x, x)), x1 = vget_low_u16(vuzp2q_u16(x, x));
        const uint16x4_t y0 = vget_low_u16(vuzp1q_u16(y, y)), y1 = vget_low_u16(vuzp2q_u16(y, y));
        vst1_u16(red + 4 * i, vshl_n_u16(redColumn ? x1 : x0, 2));
        vst1_u16(green + 4 * i, vshl_n_u16(vadd_u16(redColumn ? x0 : x1, redColumn ? y1 : y0), 1));
        vst1_u16(blue + 4 * i, vshl_n_u16(redColumn ? y0 : y1, 2));
    }
}

// The same with 4 x 4 raw pixels for one, when a small picture is wanted. work: another line's room.
static void ispRow(const IspJob *job, uint32_t row, uint16_t *line[3], uint16_t *work[3])
{
    if (job->bin == 2) {
        ispHalfRow(&job->in, row, line[0], line[1], line[2]);
        return;
    }
    ispHalfRow(&job->in, 2 * row, line[0], line[1], line[2]);
    ispHalfRow(&job->in, 2 * row + 1, work[0], work[1], work[2]);
    for (int c = 0; c < 3; ++c)
        for (uint32_t i = 0; i < job->columns; ++i) line[c][i] = (uint16_t)((line[c][2 * i] + line[c][2 * i + 1] + work[c][2 * i] + work[c][2 * i + 1] + 2) >> 2);
}

static inline uint32_t ispRaw(const IspIn *in, uint32_t x, uint32_t y)
{
    const uint8_t *p = in->raw + (size_t)in->stride * y + x / 4 * 5;
    return (uint32_t)p[x & 3] << 2 | ((p[4] >> (2 * (x & 3))) & 3);
}

static float ispShade(const float *grid, float x, float y)                      // 0 to 1 each
{
    x *= kIspGrid - 1, y *= kIspGrid - 1;
    const int i = x >= kIspGrid - 1 ? kIspGrid - 2 : (int)x, j = y >= kIspGrid - 1 ? kIspGrid - 2 : (int)y;
    const float *g = grid + j * kIspGrid + i;
    return ispMix(ispMix(g[0], g[1], x - i), ispMix(g[kIspGrid], g[kIspGrid + 1], x - i), y - j);
}

// ---- white ----------------------------------------------------------------------------------------------------------------------------
// The mean colour of those of 32 x 24 places that some lamp or the sky could have made of grey. Also how bright the whole is (0 to 1).
static int ispWhite(const IspJob *job, const float start[2], float white[2], float *brightness)
{
    const IspIn *in = &job->in;
    const int redLine = in->bayer >> 1, redColumn = in->bayer & 1;
    float sum[2] = {0, 0}, weight = 0, light = 0;
    int good = 0;
    for (uint32_t zy = 0; zy < 24; ++zy) {
        for (uint32_t zx = 0; zx < 32; ++zx) {
            uint32_t total[3] = {0, 0, 0}, most = 0;
            for (uint32_t n = 0; n < 16; ++n) {
                const uint32_t x = (uint32_t)((zx * 4 + (n & 3)) * (in->width - 8) / 128) & ~1u, y = (uint32_t)((zy * 4 + (n >> 2)) * (in->height - 4) / 96) & ~1u;
                const uint32_t r = ispRaw(in, x + redColumn, y + redLine), b = ispRaw(in, x + !redColumn, y + !redLine);
                const uint32_t g = (ispRaw(in, x + !redColumn, y + redLine) + ispRaw(in, x + redColumn, y + !redLine)) / 2;
                total[0] += r, total[1] += g, total[2] += b;
                most = r > most ? r : most, most = g > most ? g : most, most = b > most ? b : most;
            }
            float v[3];
            for (int c = 0; c < 3; ++c) {
                v[c] = ((float)total[c] / 16 - in->black) / (1023 - in->black);
                v[c] = v[c] < 0 ? 0 : v[c] * ispShade(job->shade[c], (zx + 0.5f) / 32, (zy + 0.5f) / 24);
            }
            light += v[1] < 1 ? v[1] : 1;
            if (most > 1000 || v[1] < 0.008f || v[0] < 0.002f || v[2] < 0.002f) continue;
            // Along the line from candle light to shade red falls about as blue rises; away from it is a coloured thing.
            const float x = logf(v[1] / v[0] / start[0]), y = logf(v[1] / v[2] / start[1]);
            if (fabsf(x + 0.9f * y) > 0.3f || y < -0.4f || y > 0.75f) continue;
            const float w = v[1] < 0.3f ? v[1] : 0.3f;
            sum[0] += w * x, sum[1] += w * y, weight += w;
            ++good;
        }
    }
    *brightness = light / (24 * 32);
    if (good < 38) return 0;                                                    // one in twenty
    white[0] = start[0] * expf(sum[0] / weight);
    white[1] = start[1] * expf(sum[1] / weight);
    return 1;
}

// ---- a frame --------------------------------------------------------------------------------------------------------------------------
static void ispForget(IspState *s)                                              // a new stream begins
{
    s->begun = s->beforeGood = 0;
}
static void ispFree(IspState *s)
{
    free(s->before);
    memset(s, 0, sizeof *s);
}

static float ispCurve(float v)                                                  // light 0 to 1 to signal 0 to 1
{
    const float s = v <= 0.0031308f ? 12.92f * v : 1.055f * powf(v, 1 / 2.4f) - 0.055f;
    return ispMix(s, s * s * (3 - 2 * s), 0.25f);                               // a little more contrast
}

// Everything that is the same for all rows. 0: good, the rows can be made; else nothing can.
static int ispPrepare(IspJob *job, const IspTuning *tuning, IspState *state, const IspIn *in, const IspOut *out)
{
    memset(job, 0, sizeof *job);
    if (!in->raw || in->width < 64 || in->height < 64 || (in->width & 7) || (in->height & 3) || in->stride < in->width / 4 * 5 || in->black >= 1000 || in->bayer < 0 ||
        in->bayer > 3 || out->width < 16 || out->height < 16 || (out->width & 1) || (out->height & 1) || !out->plane[0] || (!out->bgra && !out->plane[1]) ||
        out->width > in->width || out->height > in->height) return -1;
    job->in = *in;
    job->out = *out;
    job->state = state;

    // The largest part of the frame, from its middle, with the picture's shape.
    const uint32_t halfWidth = in->width / 2, halfHeight = in->height / 2;
    float width = halfWidth, height = halfHeight;
    if ((float)out->width / out->height > width / height) height = width * out->height / out->width;
    else width = height * out->width / out->height;
    job->bin = width / out->width >= 2 ? 4 : 2;
    job->columns = in->width / job->bin;
    job->rows = in->height / job->bin;
    const float unit = job->bin / 2;
    job->scale = width / out->width / unit;
    job->left = (halfWidth - width) / 2 / unit;
    job->top = (halfHeight - height) / 2 / unit;

    for (int c = 0; c < 3; ++c) for (int i = 0; i < kIspGrid * kIspGrid; ++i) job->shade[c][i] = in->plain || !tuning->shade[c][i] ? 1 : tuning->shade[c][i] / 32.0f;
    float digital = 1;
    if (in->plain) {
        job->gain[0] = job->gain[1] = job->gain[2] = 1;
        for (int i = 0; i < 9; i += 4) job->matrix[i] = 1;
    } else {
        float white[2] = {tuning->white[0], tuning->white[1]}, brightness = 0.15f;
        const int found = ispWhite(job, tuning->white, white, &brightness);
        const float lift = ispClamp(0.13f / (brightness + 0.001f), 1, 3);       // where the sensor's longest exposure is not enough
        if (!state->begun) {
            state->white[0] = white[0], state->white[1] = white[1], state->digital = lift;
            state->begun = 1;
        } else {
            if (found) for (int i = 0; i < 2; ++i) state->white[i] = ispMix(state->white[i], white[i], 0.1f);
            state->digital = ispMix(state->digital, lift, 0.1f);
        }
        digital = state->digital;
        job->gain[0] = state->white[0] * digital, job->gain[1] = digital, job->gain[2] = state->white[1] * digital;
        // How warm the light is, from the gains: about -1 at 3000 K, 0 at 5000 K, a quarter at 6500 K. An estimate, only for mixing matrices.
        const float warm = logf(state->white[0] / state->white[1] * tuning->white[1] / tuning->white[0]);
        const float place = warm < 0 ? ispClamp(2 + 2 * warm, 0, 2) : ispClamp(2 + 4 * warm, 2, 3);
        const int i = place >= 3 ? 2 : (int)place;
        for (int n = 0; n < 9; ++n) job->matrix[n] = ispMix(tuning->matrix[i][n], tuning->matrix[i + 1][n], place - i);
    }
    for (int i = 0; i < kIspTone; ++i) {
        const float v = (float)i / (kIspTone - 1);
        job->tone[i] = (uint16_t)lroundf(255 * 64 * (in->plain ? v : ispCurve(v)));
    }

    // Noise: the higher the gain, the bigger a change must be to count as one.
    const float noise = in->gain * digital, steps = 4 + 3.5f * log2f(noise < 1 ? 1 : noise);
    job->least = noise > 4 ? 90 : noise > 1.5f ? 120 : 170;
    job->slope = (int)((256 - job->least) / steps);
    if (!out->bgra && !in->plain) {
        const size_t bytes = (size_t)out->width * out->height * 3 / 2;
        if (!state->before || state->beforeWidth != out->width || state->beforeHeight != out->height) {
            free(state->before);
            state->before = malloc(bytes);
            state->beforeWidth = out->width, state->beforeHeight = out->height;
            state->beforeGood = 0;
        }
        job->filter = state->before != NULL;
    } else state->beforeGood = 0;
    return 0;
}

// One line of bytes against the same line of the last picture. step: 1, or 2 where two values alternate.
static void ispQuiet(const IspJob *job, uint8_t *restrict now, uint8_t *restrict before, uint32_t count, int16_t *restrict change, uint32_t step)
{
    if (!job->state->beforeGood) {
        memcpy(before, now, count);
        return;
    }
    int16_t *d = change + 2;
    for (uint32_t i = 0; i < count; ++i) d[i] = (int16_t)(now[i] - before[i]);
    d[-1] = d[-2] = 0, d[count] = d[count + 1] = 0;
    const int16_t *l = d - step, *r = d + step;
    const int least = job->least, slope = job->slope;
    for (uint32_t i = 0; i < count; ++i) {
        const int size = (abs(l[i]) + 2 * abs(d[i]) + abs(r[i])) >> 2;
        const int w = least + slope * size, part = w > 256 ? 256 : w;
        const uint8_t v = (uint8_t)(before[i] + ((d[i] * part + 128) >> 8));
        now[i] = before[i] = v;
    }
}

// Output rows [from, to), both even. Different rows can be made at the same time. 0: good.
static int ispRows(const IspJob *job, uint32_t from, uint32_t to)
{
    const IspOut *out = &job->out;
    const uint32_t w = out->width, columns = job->columns, raw = job->in.width / 2;
    const size_t room = (size_t)raw + 16;
    uint16_t *lines = malloc(sizeof(uint16_t) * room * 9);
    float *mixed = malloc(sizeof(float) * (room + (size_t)w * 4) * 3);
    uint16_t *signal = malloc(sizeof(uint16_t) * 6 * (size_t)w);
    int16_t *change = malloc(sizeof(int16_t) * ((size_t)w + 8));
    uint32_t *at = malloc(sizeof(uint32_t) * (size_t)w);
    float *part = malloc(sizeof(float) * (size_t)w);
    const int good = lines && mixed && signal && change && at && part;
    if (good) {
        uint16_t *slot[3][3];
        for (int s = 0; s < 3; ++s) for (int c = 0; c < 3; ++c) slot[s][c] = lines + room * (3 * s + c);
        uint32_t held[2] = {~0u, ~0u};
        float *mix[3], *pixel[3], *shade[3];
        for (int c = 0; c < 3; ++c) mix[c] = mixed + room * c, pixel[c] = mixed + room * 3 + (size_t)w * c, shade[c] = mixed + room * 3 + (size_t)w * (3 + c);
        for (uint32_t x = 0; x < w; ++x) {
            float p = (x + 0.5f) * job->scale - 0.5f + job->left;
            if (job->in.half) p = columns - 1 - p;
            p = ispClamp(p, 0, columns - 1.001f);
            at[x] = (uint32_t)p, part[x] = p - at[x];
        }
        for (uint32_t y = from; y < to; ++y) {
            float p = (y + 0.5f) * job->scale - 0.5f + job->top;
            if (job->in.half) p = job->rows - 1 - p;
            p = ispClamp(p, 0, job->rows - 1.001f);
            const uint32_t row = (uint32_t)p;
            const float t = p - row;
            for (uint32_t n = row; n <= row + 1; ++n) {                         // slot n & 1 holds line n
                if (held[n & 1] == n) continue;
                ispRow(job, n, slot[n & 1], slot[2]);
                held[n & 1] = n;
            }
            if (y == from || !(y & 15)) {
                const float middle = ispClamp(((y & ~15u) + 8 + 0.5f) * job->scale - 0.5f + job->top, 0, job->rows - 1);
                const float v = (job->in.half ? job->rows - 1 - middle : middle) / job->rows;
                for (int c = 0; c < 3; ++c)
                    for (uint32_t x = 0; x < w; ++x) shade[c][x] = ispShade(job->shade[c], (at[x] + part[x]) / columns, v) * job->gain[c];
            }
            const float black = 4.0f * job->in.black, white = 1 / (4092 - black);
            for (int c = 0; c < 3; ++c) {
                const uint16_t *restrict a = slot[row & 1][c], *restrict b = slot[(row + 1) & 1][c];
                float *restrict m = mix[c];
                for (uint32_t i = 0; i < columns; ++i) m[i] = (a[i] + ((float)b[i] - a[i]) * t - black) * white;
                float *restrict o = pixel[c];
                const float *restrict g = shade[c];
                for (uint32_t x = 0; x < w; ++x) o[x] = m[at[x]] + (m[at[x] + 1] - m[at[x]]) * part[x];
                for (uint32_t x = 0; x < w; ++x) {
                    const float v = o[x] * g[x];
                    o[x] = v < 0 ? 0 : v > 1 ? 1 : v;                           // what is white stays white, whatever the gains
                }
            }
            uint16_t *restrict r = signal + (y & 1) * 3 * (size_t)w, *restrict g = r + w, *restrict b = g + w;
            {
                const float *m = job->matrix, *restrict pr = pixel[0], *restrict pg = pixel[1], *restrict pb = pixel[2];
                const float top = kIspTone - 1;
                for (uint32_t x = 0; x < w; ++x) {
                    const float vr = m[0] * pr[x] + m[1] * pg[x] + m[2] * pb[x], vg = m[3] * pr[x] + m[4] * pg[x] + m[5] * pb[x], vb = m[6] * pr[x] + m[7] * pg[x] + m[8] * pb[x];
                    r[x] = (uint16_t)(top * (vr < 0 ? 0 : vr > 1 ? 1 : vr));
                    g[x] = (uint16_t)(top * (vg < 0 ? 0 : vg > 1 ? 1 : vg));
                    b[x] = (uint16_t)(top * (vb < 0 ? 0 : vb > 1 ? 1 : vb));
                }
                for (uint32_t x = 0; x < w; ++x) r[x] = job->tone[r[x]], g[x] = job->tone[g[x]], b[x] = job->tone[b[x]];
            }
            uint8_t *restrict line = out->plane[0] + out->stride[0] * y;
            if (out->bgra) {
                for (uint32_t x = 0; x < w; ++x) {
                    line[4 * x] = (uint8_t)((b[x] + 32) >> 6), line[4 * x + 1] = (uint8_t)((g[x] + 32) >> 6), line[4 * x + 2] = (uint8_t)((r[x] + 32) >> 6), line[4 * x + 3] = 255;
                }
                continue;
            }
            // BT.709, 16 to 235: 0.18259 0.61423 0.06201 in 1/65536 for values 64 times too large.
            for (uint32_t x = 0; x < w; ++x) line[x] = (uint8_t)((11966u * r[x] + 40254u * g[x] + 4064u * b[x] + (16u << 22) + (1u << 21)) >> 22);
            if (job->filter) ispQuiet(job, line, job->state->before + (size_t)w * y, w, change, 1);
            if (!(y & 1)) continue;
            const uint16_t *restrict r0 = signal, *restrict g0 = r0 + w, *restrict b0 = g0 + w;
            uint8_t *restrict colour = out->plane[1] + out->stride[1] * (y / 2);
            for (uint32_t x = 0; x < w; x += 2) {
                const int sr = r0[x] + r0[x + 1] + r[x] + r[x + 1], sg = g0[x] + g0[x + 1] + g[x] + g[x + 1], sb = b0[x] + b0[x + 1] + b[x] + b[x + 1];
                colour[x] = (uint8_t)((-1649 * sr - 5547 * sg + 7196 * sb + (128 << 22) + (1 << 21)) >> 22);
                colour[x + 1] = (uint8_t)((7196 * sr - 6536 * sg - 660 * sb + (128 << 22) + (1 << 21)) >> 22);
            }
            if (job->filter) ispQuiet(job, colour, job->state->before + (size_t)w * out->height + (size_t)w * (y / 2), w, change, 2);
        }
    }
    free(lines);
    free(mixed);
    free(signal);
    free(change);
    free(at);
    free(part);
    return good ? 0 : -1;
}

// After all rows are made.
static void ispDone(const IspJob *job)
{
    if (job->filter) job->state->beforeGood = 1;
}
#endif

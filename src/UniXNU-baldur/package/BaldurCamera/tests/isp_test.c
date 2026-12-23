// SPDX-License-Identifier: BSD-2-Clause-Patent
// The way from raw to picture: against slow and simple versions, with scenes whose picture is known.
#include "BaldurCameraIsp.h"
#include <stdio.h>
#include <time.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "isp_test line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static uint32_t seed = 1;
static uint32_t any(void) {return seed = seed * 1664525u + 1013904223u, seed >> 8;}
static float noise(void) {float s = 0; for (int i = 0; i < 12; ++i) s += (any() & 0xffff) / 65536.0f; return s - 6;}

typedef struct {uint8_t *bytes; uint32_t width, height, stride; int bayer;} Raw;
static Raw rawNew(uint32_t width, uint32_t height, int bayer)
{
    Raw r = {NULL, width, height, width / 4 * 5 + 12, bayer};
    r.bytes = calloc(1, (size_t)r.stride * height + kIspMargin);
    return r;
}
static void rawPut(Raw *r, uint32_t x, uint32_t y, uint32_t v)
{
    uint8_t *p = r->bytes + (size_t)r->stride * y + x / 4 * 5;
    v = v > 1023 ? 1023 : v;
    p[x & 3] = (uint8_t)(v >> 2);
    p[4] = (uint8_t)((p[4] & ~(3 << 2 * (x & 3))) | (v & 3) << 2 * (x & 3));
}
static int colourAt(int bayer, uint32_t x, uint32_t y)              // 0 red, 1 green, 2 blue
{
    const int line = (y & 1) ^ (bayer >> 1), column = (x & 1) ^ (bayer & 1);
    return line + column;
}
static IspIn input(const Raw *r) {return (IspIn){r->bytes, r->width, r->height, r->stride, 64, r->bayer, 0, 0, 1};}

typedef struct {uint8_t *y, *c; uint32_t width, height; int bgra;} Picture;
static Picture picture(uint32_t w, uint32_t h, int bgra) {return (Picture){calloc(4, (size_t)w * h), calloc(1, (size_t)w * h), w, h, bgra};}
static void pictureFree(Picture *p) {free(p->y); free(p->c);}
static void make(const Raw *raw, const IspIn *in, const IspTuning *t, IspState *s, Picture *p, uint32_t strip)
{
    (void)raw;
    const IspOut out = {{p->y, p->c}, {p->bgra ? p->width * 4 : p->width, p->width}, p->width, p->height, p->bgra};
    IspJob job;
    CHECK(!ispPrepare(&job, t, s, in, &out));
    for (uint32_t y = 0; y < p->height; y += strip) CHECK(!ispRows(&job, y, y + strip < p->height ? y + strip : p->height));
    ispDone(&job);
}

static IspTuning flat(void)
{
    IspTuning t = {{2, 1.5f}, {{0}}, {{0}}};
    for (int i = 0; i < kIspColours; ++i) t.matrix[i][0] = t.matrix[i][4] = t.matrix[i][8] = 1;
    memset(t.shade, 32, sizeof t.shade);
    return t;
}

static void unpacking(void)
{
    for (int bayer = 0; bayer < 4; ++bayer) {
        Raw r = rawNew(64, 4, bayer);
        uint32_t v[4][64];
        for (uint32_t y = 0; y < 4; ++y) for (uint32_t x = 0; x < 64; ++x) rawPut(&r, x, y, v[y][x] = any() & 1023);
        const IspIn in = input(&r);
        uint16_t c[3][32];
        for (uint32_t row = 0; row < 2; ++row) {
            ispHalfRow(&in, row, c[0], c[1], c[2]);
            for (uint32_t i = 0; i < 32; ++i) {
                uint32_t sum[3] = {0, 0, 0};
                for (int n = 0; n < 4; ++n) sum[colourAt(bayer, n & 1, n >> 1)] += v[2 * row + (n >> 1)][2 * i + (n & 1)];
                CHECK(c[0][i] == 4 * sum[0] && c[1][i] == 2 * sum[1] && c[2][i] == 4 * sum[2]);
                CHECK(ispRaw(&in, 2 * i, 2 * row) == v[2 * row][2 * i]);
            }
        }
        free(r.bytes);
    }
}

// Grey things under a lamp the sensor sees as coloured come out grey, everywhere, at every size.
static void grey(void)
{
    for (int bayer = 0; bayer < 4; ++bayer) {
        const float lamp[3] = {1 / 1.7f, 1, 1 / 1.75f};             // warmer than the start value
        Raw r = rawNew(1632, 1224, bayer);
        for (uint32_t y = 0; y < r.height; ++y) for (uint32_t x = 0; x < r.width; ++x) rawPut(&r, x, y, (uint32_t)(64 + 180 * lamp[colourAt(bayer, x, y)] + 0.5f));
        const IspTuning t = flat();
        IspState s = {0};
        const uint32_t sizes[3][2] = {{1280, 720}, {640, 480}, {320, 240}};
        for (int i = 0; i < 3; ++i) {
            IspIn in = input(&r);
            in.half = i & 1;
            Picture p = picture(sizes[i][0], sizes[i][1], 0);
            make(&r, &in, &t, &s, &p, 64);
            for (uint32_t k = 0; k < p.width * p.height; ++k) CHECK(abs(p.y[k] - p.y[0]) <= 1);
            for (uint32_t k = 0; k < p.width * p.height / 2; ++k) CHECK(abs(p.c[k] - 128) <= 2);
            CHECK(p.y[0] > 110 && p.y[0] < 150);
            pictureFree(&p);
        }
        ispFree(&s);
        free(r.bytes);
    }
}

// The sensor's colour bars, and which way round.
static void bars(void)
{
    for (int bayer = 0; bayer < 2; ++bayer) {
        Raw r = rawNew(1632, 1224, bayer);
        for (uint32_t y = 0; y < r.height; ++y)
            for (uint32_t x = 0; x < r.width; ++x) {
                const uint32_t bar = x * 8 / r.width, lit = (7 - bar) >> colourAt(bayer, x, y) & 1;
                rawPut(&r, x, y, y < r.height / 2 ? (lit ? 1023 : 64) : 64);
            }
        const IspTuning t = flat();
        for (int half = 0; half < 2; ++half) {
            IspState s = {0};
            IspIn in = input(&r);
            in.half = half, in.plain = 1;
            Picture p = picture(640, 480, 1);
            make(&r, &in, &t, &s, &p, 480);
            for (uint32_t bar = 0; bar < 8; ++bar) {
                const uint32_t x = half ? 639 - (bar * 80 + 40) : bar * 80 + 40, y = half ? 360 : 120;
                const uint8_t *q = p.y + 4 * (640 * y + x), *dark = p.y + 4 * (640 * (479 - y) + x);
                for (int c = 0; c < 3; ++c) CHECK(q[2 - c] == ((7 - bar) >> c & 1 ? 255 : 0) && dark[c] == 0);
                CHECK(q[3] == 255);
            }
            pictureFree(&p);
            ispFree(&s);
        }
        free(r.bytes);
    }
}

// Dark corners are lifted by the table, on the right side also when turned.
static void corners(void)
{
    Raw r = rawNew(1632, 1224, 0);
    IspTuning t = flat();
    for (int c = 0; c < 3; ++c) for (int j = 0; j < kIspGrid; ++j) for (int i = 0; i < kIspGrid; ++i) t.shade[c][j * kIspGrid + i] = (uint8_t)(32 + 4 * i);      // the right is dark
    const float lamp[3] = {0.5f, 1, 1 / 1.5f};
    for (uint32_t y = 0; y < r.height; ++y)
        for (uint32_t x = 0; x < r.width; ++x) rawPut(&r, x, y, (uint32_t)(64 + 300 * lamp[colourAt(0, x, y)] / (1 + 2.0f * (x + 0.5f) / r.width) + 0.5f));
    for (int half = 0; half < 2; ++half) {
        IspState s = {0};
        IspIn in = input(&r);
        in.half = half;
        Picture p = picture(640, 480, 0);
        make(&r, &in, &t, &s, &p, 100);
        for (uint32_t k = 0; k < 640 * 480; ++k) CHECK(abs(p.y[k] - p.y[640 * 240 + 320]) <= 3);
        pictureFree(&p);
        ispFree(&s);
    }
    free(r.bytes);
}

// Noise goes down over some frames; something that moves is there at once.
static void quiet(void)
{
    const IspTuning t = flat();
    IspState s = {0};
    Picture p = picture(640, 480, 0);
    float first = 0, last = 0;
    for (int frame = 0; frame < 12; ++frame) {
        Raw r = rawNew(1632, 1224, 0);
        const float lamp[3] = {0.5f, 1, 1 / 1.5f};
        const int moved = frame == 11;
        for (uint32_t y = 0; y < r.height; ++y)
            for (uint32_t x = 0; x < r.width; ++x) {
                const float light = moved && x > r.width / 2 ? 400 : 120;
                const float v = 64 + (light + 12 * noise()) * lamp[colourAt(0, x, y)];
                rawPut(&r, x, y, v < 0 ? 0 : (uint32_t)v);
            }
        IspIn in = input(&r);
        in.gain = 8;
        make(&r, &in, &t, &s, &p, 48);
        double sum = 0, square = 0;
        for (uint32_t y = 100; y < 300; ++y) for (uint32_t x = 100; x < 300; ++x) {const double v = p.y[640 * y + x]; sum += v, square += v * v;}
        const float deviation = (float)sqrt(square / 40000 - sum / 40000 * (sum / 40000));
        if (frame == 0) first = deviation;
        if (frame == 10) last = deviation;
        if (moved) CHECK(p.y[640 * 240 + 500] > p.y[640 * 240 + 100] + 50);
        free(r.bytes);
    }
    CHECK(last < 0.75f * first);
    pictureFree(&p);
    ispFree(&s);
}

static void refused(void)
{
    Raw r = rawNew(1632, 1224, 0);
    const IspTuning t = flat();
    IspState s = {0};
    IspJob job;
    Picture p = picture(640, 480, 0);
    const IspOut out = {{p.y, p.c}, {640, 640}, 640, 480, 0};
    IspIn in = input(&r);
    in.width = 1630;
    CHECK(ispPrepare(&job, &t, &s, &in, &out));
    in = input(&r);
    in.stride = 2000;
    CHECK(ispPrepare(&job, &t, &s, &in, &out));
    in = input(&r);
    in.bayer = 4;
    CHECK(ispPrepare(&job, &t, &s, &in, &out));
    pictureFree(&p);
    free(r.bytes);
    ispFree(&s);
}

static void speed(void)
{
    static const uint32_t cases[][4] = {{3264, 2448, 1280, 720}, {4080, 3072, 1920, 1080}, {4080, 3072, 1280, 720}, {4080, 3072, 640, 480}};
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        Raw r = rawNew(cases[i][0], cases[i][1], 1);
        for (size_t k = 0; k < (size_t)r.stride * r.height; ++k) r.bytes[k] = (uint8_t)any();
        const IspTuning t = flat();
        IspState s = {0};
        IspIn in = input(&r);
        in.gain = 4;
        Picture p = picture(cases[i][2], cases[i][3], 0);
        const clock_t start = clock();
        for (int n = 0; n < 10; ++n) make(&r, &in, &t, &s, &p, p.height);
        printf("  %u x %u -> %u x %u: %.1f ms on one processor\n", cases[i][0], cases[i][1], cases[i][2], cases[i][3], (double)(clock() - start) * 100 / CLOCKS_PER_SEC);
        pictureFree(&p);
        ispFree(&s);
        free(r.bytes);
    }
}

int main(int argc, char **argv)
{
    unpacking();
    grey();
    bars();
    corners();
    quiet();
    refused();
    if (argc > 1 && !strcmp(argv[1], "-v")) speed();
    printf("isp: all tests passed\n");
}

// SPDX-License-Identifier: MIT
// The commands of GpuTurnPackets.h against the ones that NativeMetal's own writer (Turnip's) makes out of Mesa's register headers, word by word,
// for a full picture both ways round; and a 2D engine in software that carries the commands out as Mesa describes them, against PanelTurn.h.
// The reference words were printed by work/drivers/scanout/tools/reference.cpp ("reference turn 0x100000000 0x110000000 3040 1904 12160 7616 90").
//   xcrun clang++ -std=c++20 -O2 -Wall -Wextra package/adreno840/tests/gpu_turn_packets.cpp -o /tmp/packets && /tmp/packets [file with all reference words] [the same for 270]
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <vector>
#include "../GpuTurnPackets.h"
#include "../../BaldurGopDisplay/PanelTurn.h"
#define CHECK(ok) do { if (!(ok)) { printf("FAILED line %d: %s\n", __LINE__, #ok); exit(1); } } while (0)

static const uint32_t kReference[] = {     // from the draw state packet on, before the end's cache events
    0x70438003, 0x00040000, 0, 0, 0x70e50001, 0x0000000c, 0x488c0101, 0, 0x408c0001, 0x00f03003, 0x40850001, 0x00f03003, 0x48b2d201, 0x20000000, 0x40a9bf01, 0x0000f180,
    0x48b2c085, 0x00500030, 0x03b80be0, 0, 1, 0x00017c00, 0x48b2ca83, 0, 0, 0, 0x408c1704, 0x00000030, 0x10000000, 1, 0x00000077, 0x488c2083, 0, 0, 0,
    0x40850502, 0, 0x0bdf076f, 0x48850104, 0, 0x000bdf00, 0, 0x00076f00, 0x48850702, 0, 0x0bdf076f, 0x702c0001, 0x00000003,
    0x70460001, 0x21, 0x70460001, 0x20, 0x70460001, 0x31, 0x70460001, 0x1a, 0x70928000, 0x70268000};

// Takes the commands apart again as the CP does and says what the 2D engine was told.
static std::map<uint32_t, uint32_t> registers;
static uint32_t blits, stamps[2], gEvents;
static void parse(const uint32_t *w, uint32_t n)
{
    registers.clear(), blits = gEvents = 0;
    uint32_t stamp = 0;
    auto parity = [](uint32_t v) { return uint32_t(__builtin_popcount(v) + 1) & 1; };
    for (uint32_t i = 0; i < n;) {
        const uint32_t h = w[i++];
        if (h >> 28 == 4) {
            const uint32_t count = h & 0x7f, reg = h >> 8 & 0x3ffff;
            CHECK((h >> 7 & 1) == parity(count) && (h >> 27 & 1) == parity(reg) && count && i + count <= n);
            for (uint32_t k = 0; k < count; ++k) registers[reg + k] = w[i + k];
            i += count;
        } else {
            CHECK(h >> 28 == 7);
            const uint32_t count = h & 0x3fff, op = h >> 16 & 0x7f;
            CHECK((h >> 15 & 1) == parity(count) && (h >> 23 & 1) == parity(op) && i + count <= n);
            if (op == 0x2c) ++blits, gEvents = 0;
            if (op == 0x46) ++gEvents;
            if (op == 0x3e) {
                CHECK(stamp < 2 && count == 3 && w[i] == (0x08e7u | 2 << 18 | 1 << 30));
                stamps[stamp++] = w[i + 1];
            }
            i += count;
        }
    }
    CHECK(stamp == 2);
}

int main(int count, char **names)
{
    using namespace baldur_gputurn;
    std::vector<uint32_t> words(kWords + 16, 0xeeeeeeee);
    const Blit full = {0x100000000, 0x110000000, 12160, 7616, 3040, 1904, 90, 0x120004000};
    for (uint32_t turn : {90u, 270u}) {
        Blit b = full;
        b.turn = turn;
        const uint32_t n = build(b, words.data()), before = sizeof kPreamble / 4;
        CHECK(n && n <= kWords && words[n] == 0xeeeeeeee && !memcmp(words.data(), kPreamble, sizeof kPreamble));
        // before the reference's words: idle, the first time; behind them: the second time.
        const uint32_t from = before + 1 + 4, size = sizeof kReference / 4;
        for (uint32_t i = 0; i < size; ++i) {
            const uint32_t want = turn == 270 && (i == 9 || i == 11) ? 0x00f03001 : kReference[i];
            if (words[from + i] != want) return printf("FAILED: turn %u, word %u is %08x, not %08x\n", turn, i, words[from + i], want), 1;
        }
        CHECK(words[before] == 0x70268000 && n == from + size + 5);
        if (const int file = turn == 90 ? 1 : 2; count > file) {       // all of it, against a fresh print
            FILE *f = fopen(names[file], "r");
            CHECK(f);
            std::vector<uint32_t> all;
            for (uint32_t v; fscanf(f, "%x", &v) == 1;) all.push_back(v);
            fclose(f);
            CHECK(all.size() == before + size && !memcmp(all.data(), kPreamble, sizeof kPreamble) && !memcmp(&all[before], &words[from], size * 4));
            printf("turn %u: all %zu words as Mesa's headers and NativeMetal's writer make them\n", turn, all.size());
        }
    }
    // What cannot be done is refused.
    for (int i = 0; i < 12; ++i) {
        Blit b = full;
        (i == 0 ? b.picture : i == 1 ? b.panel : b.times) += i < 2 ? 32 : i == 2 ? 4 : 0;
        if (i == 3) b.pictureStride = 12160 - 64;
        if (i == 4) b.pictureStride = 12161;
        if (i == 5) b.panelStride = 7616 - 64;
        if (i == 6) b.turn = 0;
        if (i == 7) b.turn = 180;
        if (i == 8) b.width = 16385, b.pictureStride = 65600;
        if (i == 9) b.height = 0;
        if (i == 10) b.panel = 0;
        CHECK((build(b, words.data()) == 0) == (i != 11));
    }
    // Carried out in software. ROTATE_90 is clockwise, ROTATE_270 the other way (Vulkan's names, which Turnip hands through).
    for (uint32_t turn : {90u, 270u}) {
        const uint32_t w = 336, h = 208, ps = 1408, ts = 896;
        std::vector<uint32_t> picture(ps / 4 * h), panel(ts / 4 * w, 0xdeadbeef), want = panel;
        for (uint32_t &p : picture) p = uint32_t(random());
        parse(words.data(), build({0x40000, 0x80000, ps, ts, w, h, turn, 0x1000}, words.data()));
        auto &r = registers;
        CHECK(blits == 1 && gEvents == 4 && stamps[0] == 0x1000 && stamps[1] == 0x1008);
        CHECK(r[0x8c00] == r[0x8500] && (r[0x8c00] >> 20 & 15) == 15 && (r[0x8c00] >> 8 & 0xff) == 0x30 && (r[0xb2c0] & 0xff) == 0x30 && (r[0x8c17] & 0xff) == 0x30);
        CHECK(r[0xb2c2] == 0x40000 && !r[0xb2c3] && r[0x8c18] == 0x80000 && !r[0x8c19] && r[0xb2c4] >> 3 == ps && r[0x8c1a] << 6 == ts);
        const uint32_t sw = r[0xb2c1] & 0x7fff, sh = r[0xb2c1] >> 15 & 0x7fff;
        const uint32_t x0 = r[0x8505] & 0x3fff, y0 = r[0x8505] >> 16, x1 = r[0x8506] & 0x3fff, y1 = r[0x8506] >> 16;
        CHECK(sw == w && sh == h && r[0x8501] == 0 && r[0x8502] >> 8 == w - 1 && r[0x8503] == 0 && r[0x8504] >> 8 == h - 1);
        CHECK(!x0 && !y0 && x1 == h - 1 && y1 == w - 1 && r[0x8507] == r[0x8505] && r[0x8508] == r[0x8506]);
        for (uint32_t y = y0; y <= y1; ++y)
            for (uint32_t x = x0; x <= x1; ++x) {
                const uint32_t way = r[0x8c00] & 7;
                CHECK(way == 1 || way == 3);
                const uint32_t sx = way == 1 ? y : w - 1 - y, sy = way == 1 ? h - 1 - x : x;
                panel[y * ts / 4 + x] = picture[sy * ps / 4 + sx];
            }
        const baldur_turn::Job job = {reinterpret_cast<uint8_t *>(picture.data()), ps, reinterpret_cast<uint8_t *>(want.data()), ts, w, h, turn, false};
        for (uint32_t b = 0; b < baldur_turn::bands(job); ++b) baldur_turn::band(job, b);
        CHECK(panel == want);
    }
    puts("ok");
}

// SPDX-License-Identifier: BSD-2-Clause-Patent
// baldur-turn-diff: whatever changes in a picture, the buffer that is shown holds what the full copy would have put there. Three buffers in
// rotation as PanelScan.h does it, frames that are replaced before they were shown, both directions, the turn by 180 degrees with its pictures
// in between, pictures that are not a multiple of 16, the pauses while most of the picture changes, and somebody else writing to a buffer.
//   xcrun clang++ -std=c++20 -O2 -Wall -Wextra package/BaldurGopDisplay/tests/panel_tiles.cpp -o /tmp/panel_tiles && /tmp/panel_tiles
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <set>
#include <vector>
#include "../PanelScan.h"
#include "../PanelTiles.h"
using namespace baldur_turn;

static std::mt19937 rng(20261223);
static uint32_t below(uint32_t n) { return uint32_t(rng()) % n; }
#define CHECK(ok) do { if (!(ok)) { printf("FAILED line %d: %s\n", __LINE__, #ok); exit(1); } } while (0)

// The sums written down once more, byte by byte, without vectors.
static uint64_t plainSignature(const uint8_t *in, uint64_t stride)
{
    uint64_t sum[8] = {0xc2b2ae35ull, 0x9e3779b185ebca87ull, 0xc2b2ae3d27d4eb4full, 0x165667b19e3779f9ull,
                       0x85ebca77c2b2ae63ull, 0x85ebca77ull, 0x27d4eb2f165667c5ull, 0x9e3779b1ull};
    for (uint32_t r = 0; r < 16; ++r)
        for (uint32_t c = 0; c < 8; ++c) {
            uint64_t v = 0;
            for (int b = 7; b >= 0; --b) v = v << 8 | in[r * stride + c * 8 + uint32_t(b)];
            const uint64_t x = v ^ tiles_detail::kKeys.word[r * 8 + c];
            sum[c ^ 1] += v, sum[c] += (x & 0xffffffff) * (x >> 32);
        }
    uint64_t h = 0x27d4eb2f165667c5ull;
    for (uint32_t c = 0; c < 8; ++c) h = tiles_detail::fold(h ^ sum[c], 0x9fb21c651e98df25ull) + tiles_detail::kKeys.word[c];
    h ^= h >> 32;
    return h ? h : 1;
}

struct Picture {
    uint32_t w, h, stride;                      // stride in pixels
    std::vector<uint32_t> p;
    Picture(uint32_t w_, uint32_t h_, uint32_t s) : w(w_), h(h_), stride(s), p(size_t(s) * h_) { for (uint32_t &v : p) v = uint32_t(rng()); }
    void rectangle(uint32_t kind)
    {
        const uint32_t x = below(w), y = below(h), rw = kind == 0 ? 1 : 1 + below(kind == 1 ? 40 : w), rh = kind == 0 ? 1 : 1 + below(kind == 1 ? 40 : h);
        const uint32_t colour = uint32_t(rng());
        for (uint32_t j = y; j < h && j < y + rh; ++j)
            for (uint32_t i = x; i < w && i < x + rw; ++i) p[size_t(j) * stride + i] = kind == 3 ? uint32_t(rng()) : kind == 4 ? p[size_t(j) * stride + i] ^ 1 : colour;
    }
    void scroll(uint32_t rows) { for (uint32_t y = 0; y + rows < h; ++y) memcpy(&p[size_t(y) * stride], &p[size_t(y + rows) * stride], stride * 4); }
};

struct Screen {
    std::vector<uint32_t> buffer[3], want;
    std::vector<uint64_t> known[3];
    baldur_panel::Rotation rotation;
    Buffers tiles{};
    uint64_t compared = 0, written = 0, pictures = 0, paused = 0;
    uint32_t pw, ph;                            // of the panel
    Screen(const Picture &pic) : pw((pic.h + 15) / 16 * 16), ph(pic.w)
    {
        for (auto &b : buffer) { b.resize(size_t(pw) * ph); for (uint32_t &v : b) v = 0xdeadbeef; }
        want = buffer[0];
        for (auto &k : known) k.resize(size_t((pic.w + 15) / 16) * ((pic.h + 15) / 16));
    }
    Job job(const Picture &pic, uint32_t to, uint32_t turn)
    { return {reinterpret_cast<const uint8_t *>(pic.p.data()), pic.stride * 4ull, reinterpret_cast<uint8_t *>(buffer[to].data()), pw * 4ull, pic.w, pic.h, turn, false}; }
    // As turnCopy() does it. Returns the buffer.
    uint32_t draw(const Picture &pic, uint32_t turn, bool taken)
    {
        rotation.settle(taken);
        const uint32_t to = rotation.spare();
        const Job j = job(pic, to, turn);
        CHECK(valid(j, pic.p.size() * 4, buffer[to].size() * 4) && tileCount(j) == known[to].size());
        bool fresh = false;
        const uint32_t at = tiles.begin(j, fresh);
        ++pictures;
        if (at == Buffers::kCount) {
            ++paused;
            for (uint32_t b = 0; b < bands(j); ++b) band(j, b);
        } else {
            if (fresh) memset(known[at].data(), 0, known[at].size() * 8);
            uint32_t n = 0;
            for (uint32_t b = bands(j); b--;) n += tileBand(j, b, known[at].data());        // any order
            compared += tileCount(j), written += n;
            tiles.end(at, fresh, n, tileCount(j));
        }
        rotation.hand(to, false);
        return to;
    }
    void check(const Picture &pic, uint32_t to, uint32_t turn)
    {
        Job j = job(pic, to, turn);
        for (uint32_t &v : want) v = 0xdeadbeef;
        j.panel = reinterpret_cast<uint8_t *>(want.data());
        for (uint32_t b = 0; b < bands(j); ++b) band(j, b);
        // Outside the picture (its height is no multiple of 16) nothing may be written.
        CHECK(!memcmp(want.data(), buffer[to].data(), want.size() * 4));
        for (int i = 0; i < 40; ++i) {
            const uint32_t x = below(pic.w), y = below(pic.h);
            CHECK(want[turn == 90 ? size_t(pic.w - 1 - x) * pw + y : size_t(x) * pw + pic.h - 1 - y] == pic.p[size_t(y) * pic.stride + x]);
        }
    }
    // The picture that is shown turns round, as turnOver() does it.
    void turnOver(uint32_t frames)
    {
        const uint32_t shown = rotation.next != baldur_panel::Rotation::kNone ? rotation.next : rotation.shown;
        std::vector<uint32_t> old(buffer[shown].size());
        const uint64_t bytes = old.size() * 4;
        over(reinterpret_cast<uint8_t *>(buffer[shown].data()), reinterpret_cast<uint8_t *>(old.data()), bytes);
        for (uint32_t i = 0; i <= frames; ++i) {
            rotation.settle(true);
            const uint32_t to = rotation.spare();
            const Spin s = spinAt(reinterpret_cast<uint8_t *>(old.data()), reinterpret_cast<uint8_t *>(buffer[to].data()), pw * 4ull, int32_t(pw), int32_t(ph),
                                  i == frames ? 0 : 1 - float(i) / float(frames));
            for (uint32_t b = 0; b < spinBands(s); ++b) spinBand(s, b);
            rotation.hand(to, true);
        }
    }
};

int main()
{
    // The signature: vectors and bytes agree, one bit anywhere changes it, and so does exchanging things.
    {
        std::vector<uint8_t> t(16 * 100);
        std::set<uint64_t> seen;
        for (int round = 0; round < 3000; ++round) {
            for (uint8_t &b : t) b = round % 3 == 0 ? uint8_t(rng()) : round % 3 == 1 ? uint8_t(round) : uint8_t(below(2) * 255);
            CHECK(signature(t.data(), 100) == plainSignature(t.data(), 100));
        }
        for (uint32_t bit = 0; bit < 16 * 64 * 8; ++bit) {
            uint8_t &b = t[bit / 512 * 100 + bit / 8 % 64];
            b ^= uint8_t(1 << (bit & 7));
            CHECK(seen.insert(signature(t.data(), 100)).second);
            b ^= uint8_t(1 << (bit & 7));
        }
        CHECK(seen.insert(signature(t.data(), 100)).second);
        memset(t.data(), 0, t.size());
        for (uint32_t grey = 0; grey < 256; ++grey) {
            memset(t.data(), int(grey), t.size());
            CHECK(seen.insert(signature(t.data(), 100)).second);
        }
        uint32_t *px = reinterpret_cast<uint32_t *>(t.data());                 // one lit pixel in 256 places, a line in 16 rows and columns
        for (uint32_t i = 0; i < 256; ++i) {
            memset(t.data(), 0, t.size());
            px[i / 16 * 25 + i % 16] = 0xffffffff;
            CHECK(seen.insert(signature(t.data(), 100)).second);
        }
        for (uint32_t i = 0; i < 32; ++i) {
            memset(t.data(), 0, t.size());
            for (uint32_t k = 0; k < 16; ++k) px[i < 16 ? i * 25 + k : k * 25 + i - 16] = 0xff000000;
            CHECK(seen.insert(signature(t.data(), 100)).second);
        }
        puts("signature: vectors and bytes agree; 8192 single bits, greys, dots and lines all differ");
    }
    struct {uint32_t w, h, stride, rounds;} const sizes[] = {{320, 192, 320, 3000}, {304, 200, 320, 3000}, {331, 197, 352, 3000}, {17, 16, 17, 600}, {3040, 1904, 3040, 60}};
    for (const auto &size : sizes) {
        Picture pic(size.w, size.h, size.stride);
        Screen screen(pic);
        uint32_t turn = 90, turned = 0;
        std::vector<uint32_t> before = pic.p, earlier = before;               // things blink: a picture comes back
        for (uint32_t round = 0; round < size.rounds; ++round) {
            const uint32_t what = below(1000);
            if (what >= 990) ;                                     // the picture that is shown turns
            else if (below(3) == 0) std::swap(pic.p, earlier);
            else earlier = before, before = pic.p;
            if (what < 960) for (uint32_t n = below(4); n--;) pic.rectangle(below(5));
            else if (what < 975) pic.scroll(1 + below(pic.h / 2));
            else if (what < 978) for (uint32_t &v : pic.p) v = uint32_t(rng());
            if (what >= 990 && size.rounds > 100 && screen.pw == pic.h) {        // turned over is the whole buffer, so only where the picture fills it
                screen.turnOver(2 + below(5));
                turn = 360 - turn, ++turned;
                screen.tiles.forget();
                screen.check(pic, screen.rotation.next != 3 ? screen.rotation.next : screen.rotation.shown, turn);     // the last picture of the turn is macOS's own, the other way up
                continue;
            }
            if (!below(6)) screen.tiles.rest = 0;                  // more comparing than there would be
            screen.check(pic, screen.draw(pic, turn, below(4) != 0), turn);
        }
        printf("%ux%u: %llu pictures as the full copy, %llu%% of the compared tiles written, %llu without comparing, turned over %u times, %u replaced\n", size.w, size.h,
               screen.pictures, screen.compared ? screen.written * 100 / screen.compared : 0, screen.paused, turned, screen.rotation.replaced);
    }
    {   // A still picture: two writes nothing any more, but every 512th picture draws a buffer completely.
        Picture pic(320, 192, 320);
        Screen screen(pic);
        for (int i = 0; i < 3; ++i) screen.draw(pic, 90, true);
        screen.written = screen.compared = 0;
        for (int i = 0; i < 1000; ++i) screen.draw(pic, 90, true);
        CHECK(screen.written == 0);
        for (int i = 0; i < 540; ++i) screen.draw(pic, 90, true);
        CHECK(screen.written == 240 * 2);            // two buffers take turns while the panel keeps up
    }
    {   // Somebody else draws into the buffers: with forget() at once, and shows() finds it when nobody said so.
        Picture pic(320, 192, 320);
        Screen screen(pic);
        Difference bad;
        auto none = [](const void *) {};
        for (int i = 0; i < 6; ++i) screen.draw(pic, 90, true);
        for (auto &b : screen.buffer) std::fill(b.begin(), b.end(), 0xff000000u);
        screen.tiles.forget();
        screen.check(pic, screen.draw(pic, 90, true), 90);
        for (int i = 0; i < 6; ++i) screen.draw(pic, 90, true);
        for (auto &b : screen.buffer) std::fill(b.begin(), b.end(), 0xff000000u);
        const uint32_t to = screen.draw(pic, 90, true);
        CHECK(!shows(screen.job(pic, to, 90), 1, 12, bad, none));
        for (uint32_t turn : {90u, 270u}) {
            screen.tiles.forget();
            const uint32_t now = screen.draw(pic, turn, true);
            CHECK(shows(screen.job(pic, now, turn), 7, 5000, bad, none) && !shows(screen.job(pic, now, 360 - turn), 7, 12, bad, none));
        }
        Job large = screen.job(pic, 0, 90);
        large.large = true;
        bool fresh;
        CHECK(screen.tiles.begin(large, fresh) == Buffers::kCount);
        puts("foreign writes: found, and gone with the next picture");
    }
    {   // What it costs on this Mac, one thread.
        Picture pic(3040, 1904, 3040);
        Screen screen(pic);
        const Job j = screen.job(pic, 0, 90);
        auto time = [&](auto work) {
            const auto start = std::chrono::steady_clock::now();
            for (int i = 0; i < 20; ++i) work();
            return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() / 20;
        };
        const double full = time([&] { for (uint32_t b = 0; b < bands(j); ++b) band(j, b); });
        const double all = time([&] { std::fill(screen.known[0].begin(), screen.known[0].end(), 0); for (uint32_t b = 0; b < bands(j); ++b) tileBand(j, b, screen.known[0].data()); });
        const double none = time([&] { for (uint32_t b = 0; b < bands(j); ++b) tileBand(j, b, screen.known[0].data()); });
        printf("one 3040x1904 picture, one thread, this Mac (its memory is not write-combined): full copy %.2f ms, all tiles changed %.2f ms, none changed %.2f ms\n", full, all, none);
    }
    puts("ok");
}

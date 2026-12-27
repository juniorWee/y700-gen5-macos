// SPDX-License-Identifier: BSD-2-Clause-Patent
// The lifted picture (PanelLift.h, docs/baldur-keyboard.md): where every pixel goes, the animation, what is drawn again, whose a finger is.
//   xcrun clang++ -std=c++20 -O2 -Wall -Wextra package/BaldurGopDisplay/tests/panel_lift.cpp -o /tmp/lift && /tmp/lift
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>
#include "../PanelLift.h"
using namespace baldur_lift;
using baldur_turn::Job;

#define CHECK(ok) do { if (!(ok)) { printf("  FAILED line %d: %s\n", __LINE__, #ok); exit(1); } } while (0)
constexpr uint32_t kW = 208, kH = 176, kPicture = 896, kPanel = 768, kLayer = kW * 4;      // strides with something left over
static std::mt19937 rng{11};

static void turnAll(const Job &j) { for (uint32_t b = 0; b < baldur_turn::bands(j); ++b) baldur_turn::band(j, b); }
static uint32_t step(uint32_t most, uint32_t by = kStep) { return rng() % (most / by + 1) * by; }

static void pixels()
{
    std::vector<uint32_t> picture(kPicture / 4 * kH), layer(kW * most(kH)), panel(kPanel / 4 * kW), want;
    for (uint32_t &p : picture) p = rng();
    for (uint32_t &p : layer) p = rng();
    CHECK(most(kH) == 80 && most(1904) == 944 && most(3040) == 960);
    for (uint32_t turn : {90u, 270u})
        for (uint32_t keys = 0; keys <= most(kH); keys += kFine)
            for (uint32_t shift = 0; shift <= keys; shift += kFine) {
                for (uint32_t &p : panel) p = 0xdeadbeef;
                want = panel;
                const Job all = {reinterpret_cast<uint8_t *>(picture.data()), kPicture, reinterpret_cast<uint8_t *>(panel.data()), kPanel, kW, kH, turn, false};
                const View v = {keys, shift};
                const Job upper = pictureJob(all, v);
                if (!((keys | shift) % kStep)) CHECK(!((upper.picture - all.picture) & 63) && !((upper.panel - all.panel) & 63));
                CHECK(baldur_turn::valid(upper, picture.size() * 4 - shift * kPicture, panel.size() * 4) && upper.panel == all.panel + pictureColumn(all, v) * 4);
                if (!keys) CHECK(upper.picture == all.picture && upper.panel == all.panel && upper.height == all.height);
                turnAll(upper);
                // The keyboard in up to three pieces, as it comes when only some of its bands have changed.
                const uint32_t cut = step(keys, 4), cut2 = cut + step(keys - cut, 4), ends[4] = {0, cut, cut2, keys};
                for (int i = 0; i < 3; ++i)
                    if (ends[i] < ends[i + 1]) turnAll(keysJob(all, v, reinterpret_cast<uint8_t *>(layer.data()), kLayer, ends[i], ends[i + 1]));
                for (uint32_t row = 0; row < kH; ++row)             // of the glass, said once more in plain words
                    for (uint32_t x = 0; x < kW; ++x) {
                        const uint32_t pixel = row < kH - keys ? picture[(row + shift) * (kPicture / 4) + x] : layer[(row - (kH - keys)) * kW + x];
                        const uint32_t px = turn == 90 ? row : kH - 1 - row, py = turn == 90 ? kW - 1 - x : x;
                        want[py * (kPanel / 4) + px] = pixel;
                    }
                CHECK(panel == want);                               // and nothing beside the picture was touched
            }
}

static void animation()
{
    constexpr uint64_t ms = 1000000;
    CHECK(eased(0) == 0 && eased(kMs * ms) == 65536 && eased(~0ull) == 65536 && eased(kMs * ms / 4) > 37000);
    for (int round = 0; round < 3000; ++round) {
        const auto some = [&] { const uint32_t k = step(944); return View{k, step(k)}; };
        Motion m = {};
        uint64_t now = 5 * ms + rng();
        const View first = some(), then = some(), last = some();
        m.start(first, now, 960, true);
        CHECK(m.at(now) == first && m.over(now));
        m.start(then, now, 960, false);
        CHECK(m.at(now) == first && m.moving == (first != then));
        // The other way before it has arrived: from where it is, without a jump.
        const uint64_t half = now + rng() % (300 * ms);
        View was = first;
        for (uint64_t t = now; t < half; t += 6 * ms) {
            const View v = m.at(t);
            CHECK(!(v.keys % kFine) && !(v.shift % kFine) && v.shift <= v.keys);
            CHECK(then.keys >= first.keys ? v.keys >= was.keys && v.keys <= then.keys : v.keys <= was.keys && v.keys >= then.keys);
            was = v;
        }
        const View there = m.at(half);
        m.start(last, half, 960, false);
        CHECK(m.at(half) == there);
        for (uint64_t t = half; !m.over(t); t += ms) CHECK(m.at(t).shift <= m.at(t).keys);
        CHECK(m.at(half + kMs * ms) == last && m.over(half + kMs * ms) && (!m.moving || !m.over(half + kMs * ms - 1)));
        // A lower keyboard: no row of it is asked for that it does not have.
        const uint32_t rows = step(944);
        const View low = {rows, step(rows)};
        m.start(low, half + 20 * ms, rows, false);
        for (uint64_t t = half; t < half + 300 * ms; t += 3 * ms) CHECK(m.at(t).keys <= rows && m.at(t).shift <= m.at(t).keys);
        m.start(some(), half + 21 * ms, 960, false);
        m.finish();
        CHECK(m.at(half + 21 * ms) == m.to && m.over(0));
    }
    // Slow at the end and never backwards, in steps that a refresh of 6 ms takes: none is longer than a third of the way.
    Motion m = {};
    m.start({800, 800}, 0, 800, false);
    uint32_t before = 0, pictures = 0;
    for (uint64_t t = 0; t <= kMs * ms; t += 6060606) {
        const uint32_t k = m.at(t).keys;
        CHECK(k >= before && k - before <= 80 && (t < 150000000 || k - before <= 12));
        pictures += k != before, before = k;
    }
    CHECK(pictures >= 25);
}

static void bands()
{
    // Three buffers and the boot loader's. Whatever is written to whichever, a buffer that is handed over shows the keyboard as it is.
    const uint32_t kMost = most(kH) / kStep;
    static uint8_t panel[4];
    std::vector<uint32_t> layer(kMost), shows[4];                   // a number for each band
    uint32_t keysOf[4] = {}, turnOf[4] = {}, drawn = 0, whole = 0;
    Bands changed = {};
    Buffers buffers = {};
    changed.all();
    uint32_t turn = 90, keys = kMost * kStep;
    for (int i = 0; i < 40000; ++i) {
        const uint32_t what = rng() % 100;
        if (what < 40) {
            const uint32_t first = rng() % kMost, rows = 1 + rng() % (kMost - first);
            for (uint32_t b = first; b < first + rows; ++b) layer[b] = rng();
            changed.mark(first * kStep, rows * kStep);
        } else if (what < 45) keys = step(kMost * kStep, rng() % 3 ? kStep : kFine);
        else if (what < 47) turn = 360 - turn, buffers.forget();
        else if (what < 50) {
            const uint32_t b = rng() % 4;
            shows[b].assign(kMost, 0), buffers.forget(panel + b);
        }
        const uint32_t b = rng() % 4;
        const Buffers::Rows r = buffers.draw(panel + b, turn, keys, changed);
        CHECK(r.first % kStep == 0 && (r.end % kStep == 0 || r.end == keys) && r.end <= keys && r.first <= r.end);
        if (keysOf[b] != keys || turnOf[b] != turn) CHECK(r.first == 0 && r.end == keys);
        if (shows[b].size() != kMost || keysOf[b] != keys) shows[b].assign(kMost, 0);
        for (uint32_t k = r.first / kStep; k * kStep < r.end; ++k) shows[b][k] = layer[k];
        for (uint32_t k = 0; k * kStep < keys; ++k) CHECK(shows[b][k] == layer[k]);
        keysOf[b] = keys, turnOf[b] = turn;
        drawn += r.end - r.first, whole += keys;
        const Buffers::Rows again = buffers.draw(panel + b, turn, keys, changed);
        CHECK(!keys || (!again.first && !again.end));
    }
    CHECK(drawn < whole);
    static uint8_t fifth;
    CHECK(buffers.draw(&fifth, 90, 64, changed).end == 64);
}

static void messages()
{
    const BaldurLiftMessage full = {kBaldurLiftMagic, 3040, 1904, 800, 0, 800, 800, 0};
    const auto fits = [&](void (*change)(BaldurLiftMessage &), uint32_t have, int64_t more = 0) {
        BaldurLiftMessage m = full;
        change(m);
        return good(m, 3040, 1904, have, uint64_t(int64_t(m.rows) * 3040 * 4 + more));
    };
    CHECK(fits([](auto &) {}, 0) && fits([](auto &) {}, 800) && fits([](auto &m) { m.flags = kBaldurLiftJump, m.shift = 0; }, 640));
    CHECK(fits([](auto &m) { m.first = 160, m.rows = 144; }, 800) && fits([](auto &m) { m.rows = 0; }, 800));
    CHECK(!fits([](auto &m) { m.first = 160, m.rows = 144; }, 0) && !fits([](auto &m) { m.first = 160, m.rows = 144; }, 816));
    CHECK(!fits([](auto &) {}, 0, -4) && !fits([](auto &) {}, 0, 4) && !fits([](auto &m) { m.magic = 1; }, 0) && !fits([](auto &m) { m.flags = 2; }, 0));
    CHECK(!fits([](auto &m) { m.width = 1904; }, 0) && !fits([](auto &m) { m.height = 3040; }, 0) && !fits([](auto &m) { m.shift = 816; }, 0));
    CHECK(!fits([](auto &m) { m.keys = m.rows = 960; }, 0) && fits([](auto &m) { m.keys = m.rows = 944; }, 0) && !fits([](auto &m) { m.keys = m.rows = 808; }, 0));
    CHECK(!fits([](auto &m) { m.first = 656, m.rows = 160; }, 800) && !fits([](auto &m) { m.first = 0xfffffff0u, m.rows = 32; }, 800));
    CHECK(!fits([](auto &m) { m.shift = 8; }, 800) && !fits([](auto &m) { m.first = 8, m.rows = 16; }, 800));
    const BaldurLiftMessage none = {kBaldurLiftMagic, 3040, 1904, 0, 0, 0, 0, 0};
    CHECK(good(none, 3040, 1904, 800, 0) && good(none, 3040, 1904, 0, 0) && !good(none, 3040, 1904, 800, 4) && !good(none, 0, 0, 0, 0));
    BaldurLiftMessage odd = none;
    odd.rows = 16;
    CHECK(!good(odd, 3040, 1904, 800, 0));
}

static void fingers()
{
    constexpr uint32_t h = 1904;
    const Zone down = {0, 0}, up = {800, 800}, little = {800, 320}, leaving = {0, 480};
    CHECK(unpacked(packed(little)).keys == 800 && unpacked(packed(little)).shift == 320 && unpacked(0).keys == 0);
    Fingers f = {};
    const auto at = [&](unsigned id, int32_t y, Zone z, int32_t want, bool keys) {
        const bool is = f.place(id, y, h, z);
        CHECK(is == keys && y == want);
    };
    at(1, 1500, down, 1500, false);             // nothing lifted: as it was
    at(1, 1500, up, 1500, false);               // the picture goes up under a finger that rests: it stays macOS's and does not jump
    at(1, 1100, up, 1100, false);
    at(2, 1500, up, 1500, true);                // one that lands now is the keyboard's
    at(3, 1103, up, 1903, false);               // the picture's last row, right above the keyboard
    at(4, 1104, up, 1104, true);
    at(5, 0, up, 800, false);                   // the first row that is to be seen
    at(6, 1103, little, 1423, false);
    at(2, 300, up, 300, true);                  // slid out of the keyboard: still its own
    at(3, 1800, up, 1903, false);               // slid into it: still macOS's, at the edge of its picture
    at(2, 1500, leaving, 1500, true);           // held down while the keyboard goes
    at(7, 1500, leaving, 1903, false);          // the picture is still on its way down, the keyboard counts no more
    at(8, 1200, leaving, 1680, false);
    bool seen[11] = {};
    seen[2] = seen[3] = true;
    f.frame(seen, 11);
    at(2, 1500, down, 1500, true);
    at(3, 1100, down, 1900, false);
    seen[2] = false;
    f.frame(seen, 11);
    at(2, 1500, down, 1500, false);             // lifted and put down again: decided anew
    at(4, 1500, down, 1500, false);
    int32_t y = 5;
    CHECK(!f.place(99, y, h, up) && y == 5);                    // no such finger
    // Every place on the glass belongs to the keyboard or to the row of the picture that is seen there.
    for (Zone z : {up, little, Zone{800, 0}, Zone{16, 16}})
        for (int32_t y = 0; y < int32_t(h); ++y) {
            Fingers one = {};
            int32_t row = y;
            const bool keys = one.place(0, row, h, z);
            CHECK(keys == (y >= int32_t(h - z.keys)) && row == (keys ? y : y + int32_t(z.shift)) && row < int32_t(h));
        }
}

static void reports()
{
    // A reader that sleeps now and then. What it gets is a selection of what was sent, the last one always among it, and every coming and going unless
    // more than kRoom of them were waiting.
    Reports r = {};
    uint8_t now[Reports::kBytes] = {1}, got[Reports::kBytes], want[Reports::kBytes];
    uint32_t changes = 0, seen = 0;
    uint8_t before[2] = {};
    for (int i = 0; i < 20000; ++i) {
        const uint32_t slot = rng() % 2, was = now[1 + slot * 6];
        if (rng() % 3 == 0) now[1 + slot * 6] = was == 7 ? 4 : 7, now[2 + slot * 6] = uint8_t(slot + 1), ++changes;
        now[3 + slot * 6] = uint8_t(rng());
        r.add(now);
        CHECK(r.count <= Reports::kRoom);
        if (r.count < 20 && rng() % 5) continue;
        while (r.take(got)) {
            CHECK(got[0] == 1);
            seen += (got[1] != before[0]) + (got[7] != before[1]);
            before[0] = got[1], before[1] = got[7];
            memcpy(want, got, sizeof want);
        }
        CHECK(!memcmp(want, now, sizeof now) && !r.count);
    }
    while (r.take(got)) seen += (got[1] != before[0]) + (got[7] != before[1]), before[0] = got[1], before[1] = got[7];
    CHECK(seen == changes);
    for (uint32_t i = 0; i < Reports::kRoom + 5; ++i) now[1] = i & 1 ? 7 : 4, now[3] = uint8_t(i), r.add(now);
    CHECK(r.count == Reports::kRoom && r.take(got) && got[3] == 5);                                    // the oldest go
    r.clear();
    CHECK(!r.take(got));
    for (const auto &row : r.at) for (uint8_t b : row) CHECK(!b);
}

int main()
{
    pixels(), animation(), bands(), messages(), fingers(), reports();
    puts("ok");
}

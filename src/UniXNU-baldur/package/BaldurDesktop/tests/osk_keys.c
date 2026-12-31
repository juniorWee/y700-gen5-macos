// SPDX-License-Identifier: BSD-2-Clause-Patent
//   xcrun clang -Wall -Wextra -I package/BaldurDesktop/osk package/BaldurDesktop/tests/osk_keys.c -o /tmp/osk_keys && /tmp/osk_keys
#include <assert.h>
#include <stdio.h>
#include "BaldurKeyBoard.h"

static OskBoard b;
static OskSticky mods[OskMods];
static char said[400];
static double now;

static void say(const char *what) { strlcat(said, what, sizeof said); strlcat(said, " ", sizeof said); }
static void changed(void *context, OskMod m, bool on) {
    (void)context;
    const char *const name[] = {"shift", "ctrl", "opt", "cmd"};
    char one[16];
    snprintf(one, sizeof one, "%s%s", on ? "+" : "-", name[m]);
    say(one);
}
static void handler(void *context, int finger, int key, OskEvent event) {
    (void)context; (void)finger;
    const OskKey *k = &b.key[key];
    if (k->kind == OskModifier) {
        if (event == OskPressed) osk_mod_down(mods, k->code, now, changed, NULL);
        if (event == OskReleased) osk_mod_up(mods, k->code, now, changed, NULL);
        return;
    }
    if (event != OskTyped && event != OskTypedFlick) return;
    char one[16];
    snprintf(one, sizeof one, "%s%u", (event == OskTypedFlick ? k->flick : k->label) ?: "?", osk_mods(mods));
    say(one);
    osk_mods_spent(mods, changed, NULL);
}
static OskHand hand = {.handler = handler};
static int find(uint8_t kind, uint16_t code, const char *label) {
    for (int i = 0; i < b.count; ++i)
        if (b.key[i].kind == kind && (label ? b.key[i].label && !strcmp(b.key[i].label, label) : b.key[i].code == code)) return i;
    assert(!"no such key");
    return -1;
}
static void down(int f, int key) { const OskRect r = b.key[key].r; const int hit = osk_press(&hand, &b, f, r.x + r.w / 2, r.y + r.h / 2); assert(hit == key); }
static void slide(int f, double dx, double dy) { osk_move(&hand, &b, f, hand.finger[f].x + dx, hand.finger[f].y + dy); }
static void up(int f) { osk_lift(&hand, f, false); }
static int letter(const char *l) { return find(OskText, 0, l); }
static void expect(const char *what) {
    if (strcmp(said, what)) { printf("got      %s\nexpected %s\n", said, what); assert(0); }
    said[0] = 0;
}

int main(void) {
    const double widths[] = {1214.5, 760, 2024, 1056, 1267, 661};       // landscape and portrait, in iPad points; made as small, as large as possible
    for (int size = 0; size < 6; ++size)
        for (int each = 0; each < 96; ++each) {
            const int way = each % 48;
            const OskMode m = {way & 1, (way & 1) && (way & 2), way & 4, (OskPageName)(way / 8 % 3), way >= 24 && !((way & 1) && (way & 2)), each >= 48};
            osk_layout(&b, m, widths[size]);
            assert(b.count <= 64);
            for (int i = 0; i < b.count; ++i) {
                const OskRect r = b.key[i].r;
                assert(r.x >= OskMargin - 0.01 && r.x + r.w <= b.width - OskMargin + 0.01 && r.y >= 0 && r.y + r.h <= b.height && r.w > 20);
                assert(b.key[i].bar == (i >= b.keys));
                assert(osk_key_at(&b, r.x + r.w / 2, r.y + r.h / 2) == i && !osk_handle(&b, r.x + r.w / 2, r.y + r.h / 2));
                assert(!osk_handle(&b, r.x + 1, r.y + r.h - 1) && !osk_handle(&b, r.x + r.w - 1, r.y + 1));
                for (int j = 0; j < i; ++j) {       // none on top of another
                    const OskRect o = b.key[j].r;
                    assert(r.x >= o.x + o.w - 0.01 || o.x >= r.x + r.w - 0.01 || r.y >= o.y + o.h - 0.01 || o.y >= r.y + r.h - 0.01);
                }
            }
            for (double y = OskBar; y < b.height - OskGripRoom; y += 3.7)
                for (double x = 0; x < b.width; x += 3.3) assert(osk_key_at(&b, x, y) >= 0);        // no holes
            if (b.block) {
                assert(osk_handle(&b, 8, b.height - 8) == OskLeftCorner && osk_handle(&b, b.width - 8, b.height - 8) == OskRightCorner && osk_handle(&b, b.width / 2, b.height - 8) == OskMoves);
                assert(b.grip.x > 0 && b.grip.y + b.grip.h <= b.height);
            } else if (!m.composing) {
                assert(b.grip.w >= 70 && osk_handle(&b, b.grip.x + b.grip.w / 2, 20) == OskHeight && osk_key_at(&b, b.grip.x + b.grip.w / 2, 20) < 0);
                assert(!osk_handle(&b, b.width / 2, OskBar + 30));
            } else assert(b.grip.w == 0);
            int lift = 0;                       // its key: docked, in landscape, and only where the display driver can do it
            for (int i = 0; i < b.count; ++i) lift += b.key[i].kind == OskLift;
            assert(lift == (m.lifts && !b.block && !m.composing && widths[size] >= 1000));
            OskMode other = m;
            other.composing = !m.composing;
            OskBoard c;
            osk_layout(&c, other, widths[size]);
            assert(c.keys == b.keys);
            for (int i = 0; i < b.keys; ++i) assert(!memcmp(&c.key[i], &b.key[i], sizeof(OskKey)));     // same number, same key
        }
    const double mm = 25.4 / 163;
    osk_layout(&b, (OskMode){false, false, false, OskLetters, false, false}, widths[0]);
    const OskRect q = b.key[letter("q")].r;
    printf("26 keys: a letter is %.1f x %.1f mm, gaps %.1f and %.1f mm; the keyboard is %.0f x %.1f mm, %.1f %% of the screen's height\n", q.w * mm, q.h * mm,
           OskGap * mm, OskLineGap * mm, b.width * mm, b.height * mm, b.height * mm / 118.5 * 100);
    osk_layout(&b, (OskMode){true, true, false, OskLetters, false, false}, widths[0]);
    const OskRect n = b.key[find(OskNine, 5, NULL)].r;
    printf(" 9 keys: a key is %.1f x %.1f mm; the block is %.0f x %.1f mm\n", n.w * mm, n.h * mm, b.width * mm, b.height * mm);
    assert(q.w * mm > 9 && q.h * mm > 8.5 && b.height * mm / 118.5 < 0.45);

    osk_layout(&b, (OskMode){false, false, false, OskLetters, false, false}, widths[0]);
    const int a = letter("a"), Q = letter("q"), w = letter("w"), shift = find(OskModifier, OskShift, NULL), cmd = find(OskModifier, OskCommand, NULL), ctrl = find(OskModifier, OskControl, NULL);
    down(0, a); expect(""); up(0); expect("a0 ");                                                    // typed when the finger leaves
    down(0, a); down(1, Q); expect("a0 "); up(0); expect(""); up(1); expect("q0 ");                 // rolled over: the order of the presses
    down(0, a); down(1, Q); up(1); up(0); expect("a0 q0 ");
    down(0, a); slide(0, 2, 30); up(0); expect("@0 ");                                               // flick
    down(0, a); slide(0, 2, 30); slide(0, 1, 3); up(0); expect("a0 ");                               // and back
    down(0, a); slide(0, 2, 30); down(1, Q); up(1); up(0); expect("@0 q0 ");
    down(0, Q); slide(0, 105, 4); up(0); expect("w0 ");                                              // slid to the next key
    down(0, Q); osk_lift(&hand, 0, true); expect("");                                                // cancelled (a palm)
    down(0, find(OskReturn, 0x24, NULL)); slide(0, 0, -200); up(0); expect("");                      // slid off the key
    down(0, find(OskReturn, 0x24, NULL)); slide(0, 0, -200); slide(0, 0, 0); up(0); expect("?0 ");  // and back on it
    for (int i = 0; i < OskFingers; ++i) assert(!hand.finger[i].down && !hand.finger[i].live);

    now = 2; down(0, shift); now = 2.1; up(0); down(0, a); up(0); down(0, Q); up(0); expect("+shift a1 -shift q0 ");       // for one key
    now = 3; down(0, a); down(1, shift); up(0); now = 3.1; up(1); down(0, Q); up(0); expect("a0 +shift q1 -shift ");        // rolled into Shift
    now = 4; down(0, shift); now = 5; down(1, a); up(1); down(1, Q); up(1); up(0); expect("+shift a1 q1 -shift ");          // held
    now = 6; down(0, shift); up(0); now = 6.2; down(0, shift); up(0); down(0, a); up(0); down(0, Q); up(0); now = 8; down(0, shift); up(0);
    expect("+shift -shift +shift a1 q1 -shift ");                                                                                        // twice: stays
    now = 9; down(0, shift); up(0); now = 10; down(0, shift); up(0); expect("+shift -shift ");                              // changed one's mind
    now = 11; down(0, shift); now = 12; up(0); expect("+shift -shift ");                                                    // rested on it
    now = 13; down(0, ctrl); now = 13.1; up(0); down(0, cmd); now = 13.2; up(0); down(0, w); up(0); expect("+ctrl +cmd w10 -ctrl -cmd ");
    now = 14; down(0, cmd); down(1, w); up(1); down(1, w); up(1); up(0); expect("+cmd w8 w8 -cmd ");
    now = 15; down(0, cmd); slide(0, 90, 90); down(1, w); up(1); now = 16; up(0); expect("+cmd w8 -cmd ");                  // a modifier is held wherever the finger slides
    now = 17; down(0, shift); osk_lift(&hand, 0, true); assert(!mods[OskShift].fingers); now = 18; down(0, shift); up(0); expect("+shift -shift ");
    now = 19; down(0, ctrl); now = 19.1; down(1, ctrl); up(1); up(0); expect("+ctrl ");      // two fingers on it at once are one press
    now = 20; down(0, ctrl); up(0); expect("-ctrl ");
    assert(!osk_mods(mods));

    uint16_t code;
    bool s;
    assert(osk_ascii('a', &code, &s) && code == 0x00 && !s && osk_ascii('A', &code, &s) && code == 0x00 && s && osk_ascii('?', &code, &s) && code == 0x2c && s);
    assert(osk_ascii(' ', &code, &s) && code == 0x31 && !s && osk_ascii('~', &code, &s) && code == 0x32 && s && osk_ascii('0', &code, &s) && code == 0x1d && !s);
    assert(osk_ascii('z', &code, &s) && code == 0x06 && osk_ascii('v', &code, &s) && code == 0x09 && osk_ascii('"', &code, &s) && code == 0x27 && s);
    assert(!osk_ascii(0x3002, &code, &s) && !osk_ascii('\n', &code, &s) && !osk_ascii(1, &code, &s));
    for (uint32_t c = 0x20; c < 0x7f; ++c) assert(osk_ascii(c, &code, &s));
    puts("all passed");
}

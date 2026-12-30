// SPDX-License-Identifier: MIT
// The start menu of stage0: two rows, one key, a countdown. stage0.S calls menu() with a small stack; it answers which kernel starts.
//
// It runs before any system: MMU and caches off, so every access must be aligned and every store goes straight to memory. There is no writable
// data (stage0.ld refuses it) and no address that depends on where the loader put us (build.sh refuses such relocations).
//
// The picture is drawn only if the device tree says that the splash screen's memory is where the settings say. Otherwise nothing is drawn; the
// key, the countdown and the counter work all the same.
#include "gen/art.h"

typedef unsigned char u8; typedef unsigned int u32; typedef unsigned long long u64;

struct settings {           // the same block as in stage0.S and bootimage.py
    char magic[8];
    u32 mode, window;       // ms
    u64 macos, android, asize, counter;
    u32 limit, room;
    u64 key, fb, stack;
    u32 hold, total;        // ms
    u64 pmic; u32 mark, zero[7];                                    // the PMIC arbiter, and (address << 8 | block) << 8 | register of the lasting request
};
_Static_assert(sizeof(struct settings) == 128 && __builtin_offsetof(struct settings, key) == 56 && __builtin_offsetof(struct settings, total) == 84 && __builtin_offsetof(struct settings, pmic) == 88, "settings");

enum { MACOS_STARTS, ANDROID_STARTS };
enum { PRESS_MS = 50, RELEASE_MS = 20 };                            // so long must the key be down (up) to count as pressed (released)

static inline u64 now(void) { u64 t; __asm__ volatile("isb\n\tmrs %0, cntvct_el0" : "=r"(t)); return t; }
static inline u64 ticks_per_ms(void) { u64 f; __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(f)); return f / 1000; }
static inline void barrier(void) { __asm__ volatile("dsb sy" ::: "memory"); }


// ---- the device tree -----------------------------------------------------------------------------------------------------------------------

enum { PANEL_WIDTH = 1904, PANEL_HEIGHT = 3040, STRIDE = 4 * PANEL_WIDTH };
enum { NODE = 1, NODE_END = 2, PROPERTY = 3, NOTHING = 4 };

static inline u32 be(const u32 *p) { return __builtin_bswap32(*p); }

// Is the text at s, of which at most `room` bytes may be read, this word? A node's name may go on with "@address".
static int is(const u8 *s, u64 room, const char *word, u8 also)
{
    for (; room; s++, word++, room--) {
        if (!*word) return !*s || *s == also;
        if (*s != (u8)*word) return 0;
    }
    return 0;
}

// Does /reserved-memory/splash_region say `reg = <fb, at least one whole picture>`? Reads aligned words and bytes inside the tree only.
static int splash_is_at(const u32 *tree, u64 fb)
{
    if (!tree || (u64)tree & 7 || be(tree) != 0xd00dfeed) return 0;
    const u32 total = be(tree + 1), nodes = be(tree + 2), names = be(tree + 3), names_size = be(tree + 8), nodes_size = be(tree + 9);
    if (total >> 24 || nodes & 3 || nodes > total || nodes_size > total - nodes || names > total || names_size > total - names) return 0;
    const u32 *p = tree + nodes / 4, *const end = p + nodes_size / 4;
    u32 depth = 0, inside = 0;                                      // inside: 1 = /reserved-memory, 2 = its splash_region
    while (p < end) {
        const u32 what = be(p++);
        if (what == NODE) {
            const u8 *const name = (const u8 *)p; const u64 room = (u64)(end - p) * 4; u64 n = 0;
            while (n < room && name[n]) n++;
            if (n == room) return 0;
            depth++;
            if (depth == 2 && is(name, room, "reserved-memory", 0)) inside = 1;
            if (depth == 3 && inside == 1 && is(name, room, "splash_region", '@')) inside = 2;
            p += n / 4 + 1;
        } else if (what == NODE_END) {
            if (!depth || depth == inside + 1) return 0;            // the end of the place we were looking in (or of the tree)
            depth--;
        } else if (what == PROPERTY) {
            if (end - p < 2) return 0;
            const u32 size = be(p), name = be(p + 1);
            p += 2;
            if (size > (u64)(end - p) * 4) return 0;
            if (inside == 2 && depth == 3 && name < names_size && is((const u8 *)tree + names + name, names_size - name, "reg", 0))
                return size == 16 && ((u64)be(p) << 32 | be(p + 1)) == fb && ((u64)be(p + 2) << 32 | be(p + 3)) >= (u64)STRIDE * PANEL_HEIGHT;
            p += (size + 3) / 4;
        } else if (what != NOTHING) return 0;
    }
    return 0;
}


// ---- the picture ---------------------------------------------------------------------------------------------------------------------------

// Places in the landscape picture, 3040 x 1904, as macOS shows it: picture (x, y) is panel pixel (y, 3039 - x). A column of the picture is a
// piece of one panel row. art.py has drawn everything; here runs of one colour are copied. Every store is aligned: 4 bytes at an odd end, else 8.
static void show(u8 *fb, u32 picture, u32 x, u32 y, u32 from, u32 to)       // the columns from..to-1 of a picture whose corner is at (x, y)
{
    const u32 *column = COLUMN + PICTURE[picture].at + from; const u32 height = PICTURE[picture].height;
    for (u32 c = from; c < to; c++) {
        const unsigned short *run = RUN + *column++;
        u32 *p = (u32 *)(fb + (u64)(PANEL_HEIGHT - 1 - (x + c)) * STRIDE) + y;
        for (u32 left = height; left;) {
            const u32 what = *run++, colour = COLOUR[what >> 8]; u32 n = what & 255;
            left -= n;
            if ((u64)p & 4) { *p++ = colour; n--; }
            u64 *two = (u64 *)p; const u64 both = colour | (u64)colour << 32;
            for (; n > 1; n -= 2) *two++ = both;
            p = (u32 *)two;
            if (n) *p++ = colour;
        }
    }
}

static void whole(u8 *fb, u32 picture, u32 x, u32 y) { show(fb, picture, x, y, 0, PICTURE[picture].width); }
static u32 card(int chosen) { return CARD_X + (chosen == ANDROID_STARTS ? CARD_STEP : 0); }
static void show_cards(u8 *fb, int chosen) { whole(fb, chosen == ANDROID_STARTS ? CARDS_ANDROID : CARDS_MACOS, AREA_X, AREA_Y); }
static void show_seconds(u8 *fb, int chosen, u32 n) { whole(fb, COUNT_0 + (n < MOST_SECONDS ? n : MOST_SECONDS), card(chosen) + COUNT_X, COUNT_Y); }     // 0: "starts now"
static void show_bar(u8 *fb, int chosen, u32 from, u32 to) { show(fb, BAR, card(chosen) + BAR_X, BAR_Y, from, to); }


// ---- the key -------------------------------------------------------------------------------------------------------------------------------

static inline u64 earlier(u64 a, u64 b) { return a < b ? a : b; }

// Nothing keeps the menu open beyond `last`, not even a key that is down at that moment: the watchdog is running.
static int choose(const struct settings *s, volatile u32 *pin, u8 *fb, int chosen, u64 began)
{
    pin[0] |= 3;                                                    // the pull-up, as in Android's own device tree
    barrier();
    const u64 ms = ticks_per_ms(), window = s->window * ms, last = began + s->total * ms;
    if (fb) {
        for (u64 p = (u64)fb, end = p + (u64)STRIDE * PANEL_HEIGHT; p < end; p += 64) __asm__ volatile("dc civac, %0" :: "r"(p) : "memory");
        barrier();                                                  // no line the loader may have left in a cache falls onto the picture later
        whole(fb, SCREEN, 0, 0); show_cards(fb, chosen);
    }
    u64 t = now();
    const u64 settled = t + ms;                                     // the pull-up needs a moment: do not look before 1 ms is over
    while (t < settled) t = now();
    u64 end = earlier(t + window, last), changed = t, pressed = 0, since = t; u32 shown = ~0u, bar = 0;
    int low = 0, counted = 0;                                       // counted: a real press is going on. Let go, it moves the choice; held, it starts what is chosen
    for (;;) {
        t = now();
        if (t >= last) break;
        const int level = !(pin[1] & 1);                            // low = pressed
        if (level != low) { low = level; changed = t; }
        if (low && !counted && t - changed >= PRESS_MS * ms) {
            counted = 1; pressed = changed;
        }
        if (!low && counted && t - changed >= RELEASE_MS * ms) {
            counted = 0;
            chosen = !chosen;
            end = earlier(t + window, last);
            since = t; shown = ~0u; bar = 0;
            if (fb) show_cards(fb, chosen);
        }
        if (low && counted && t - pressed >= s->hold * ms) break;
        if (t >= end && !low && !counted) break;                    // a press that has begun still counts
        if (!fb || t >= end) continue;
        const u32 seconds = (u32)((end - t + 1000 * ms - 1) / (1000 * ms)), full = (u32)((t - since) * BAR_WIDTH / (end - since));
        if (seconds != shown) { shown = seconds; show_seconds(fb, chosen, seconds); }
        if (full > bar) { show_bar(fb, chosen, bar, full); bar = full; }
    }
    if (fb) { show_seconds(fb, chosen, 0); show_bar(fb, chosen, bar, BAR_WIDTH); }      // it stays until the chosen system draws
    return chosen;
}


// ---- the lasting request -------------------------------------------------------------------------------------------------------------------

// On this tablet the supply can fail several times during one restart, and RAM forgets. So whoever wants Android next also leaves two bytes in a small memory
// of the power chip, which keeps its own log of starts through the same failures (package/BaldurLab/NextStart.h). It is only read here, through the
// arbiter's observer channel, which cannot write; the system that comes up removes it. A second failure in the middle of a start therefore finds it again.
#ifndef GET                                                         // tests/check_menu.c has a model of the arbiter
#define GET(p) (*(p))
#define PUT(p, v) (*(p) = (v))
#endif
enum { MARK_FIRST = 0x44, MARK_SECOND = 0xbb };

static int pmic_byte(volatile u32 *observer, u32 reg)               // -1: no answer
{
    int before = -1;
    for (u32 i = 0; i < 6; i++) {                                   // until it says the same twice: now and then one answer belongs to the question before
        PUT(observer, 1u << 27 | reg << 4);
        barrier();
        const u64 end = now() + 2 * ticks_per_ms();
        u32 status;
        do status = GET(observer + 2); while (!(status & 1) && now() < end);
        if (!(status & 1) || status & 0x7e) return -1;
        const int value = GET(observer + 6) & 255;
        if (value == before) return value;
        before = value;
    }
    return -1;
}

static int marked(const struct settings *s)
{
    volatile u32 *const core = (volatile u32 *)s->pmic;
    if (!core || !s->mark || GET(core) >> 28 != 8) return 0;        // the places below are those of version 8
    const u32 channels = GET(core + 1) & 0x1fff, block = s->mark >> 8, reg = s->mark & 255;
    for (u32 n = 0; n < channels; n++) {
        if ((GET(core + 0x3000 / 4 + n) & 0x1fff) != block) continue;
        volatile u32 *const observer = core + (0xc0000 + 0x20 * n) / 4;
        return pmic_byte(observer, reg) == MARK_FIRST && pmic_byte(observer, reg + 1) == MARK_SECOND;
    }
    return 0;
}


// ---- the counter and the request -----------------------------------------------------------------------------------------------------------

// One line of RAM that lives through a restart: +0 "UNXSTART", +8 count, +12 inverted count, +16 "UNXDROID" if macOS wants Android to start next
// (package/BaldurLab/NextStart.h in the kernel's source writes it). x0 = device tree, x1 = settings, x2 = the clock when stage0 began.
int menu(const u32 *tree, const struct settings *s, u64 began)
{
    const u64 magic = 0x54524154534e5855, next_android = 0x44494f5244584e55;
    volatile u64 *const line = (volatile u64 *)s->counter; volatile u32 *const pin = (volatile u32 *)s->key;
    u32 count = 0;
    if (line) {
        __asm__ volatile("dc civac, %0" :: "r"(line) : "memory");   // take what is in RAM, not a line the loader may have left in a cache
        barrier();
        if (line[2] == next_android) {                              // at once, without a menu, and only this time
            line[2] = 0;
            line[0] = 0;                                            // a macOS that could ask did not crash
            barrier();
            return ANDROID_STARTS;
        }
        if (s->limit && line[0] == magic) {
            const u64 both = line[1];
            if ((u32)both == ~(u32)(both >> 32)) count = (u32)both;
        }
    }
    const int crashed = line && s->limit && count >= s->limit;
    // The pin must be a plain input (function 0, not driven). If it is not, there is no key: no menu and no waiting. The mark counts only with the menu:
    // it lasts, and an Android that hangs would never take it away, so there must be a way past it.
    const int key = pin && !(pin[0] & 0x23c);
    int chosen = crashed || (key && marked(s)) ? ANDROID_STARTS : MACOS_STARTS;
    if (key) chosen = choose(s, pin, s->fb && splash_is_at(tree, s->fb) ? (u8 *)s->fb : 0, chosen, began);
    if (line && chosen == ANDROID_STARTS) line[0] = 0;              // the next start counts from new
    if (line && s->limit && chosen == MACOS_STARTS) {
        count = crashed ? 1 : count + 1;
        line[1] = count | (u64)~count << 32;
        line[0] = magic;
    }
    barrier();
    return chosen;
}

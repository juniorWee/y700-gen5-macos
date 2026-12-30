// start/menu.c built for the Mac with the address and undefined-behaviour checks: every read and write inside its memory, every access aligned (on the
// tablet an unaligned one is a crash, because the MMU is off; this processor would forgive it).
//   check_menu TREE...     each file is a device tree with "@SPLASHB" in place of the panel's address; prints one line per tree: found or not
// Then damaged copies of the first tree (only: no bad access, no endless loop, "found" only for an address that stands in the tree), then whole menus.
#include <pthread.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned model_get(volatile unsigned *p);
static void model_put(volatile unsigned *p, unsigned v);
#define GET(p) model_get(p)
#define PUT(p, v) model_put(p, v)
#include "../start/menu.c"

// The arbiter with 40 channels, the wanted block on number 33. An answer may belong to the question before (late), never come (dead) or be an error.
enum { ARBITER = 0x10000000, CHANNELS = 40, MINE = 33, BLOCK_IS = 0x0b6 };
static struct { u32 version, asked, writes, status; u8 reg[256], before; int late, dead; } chip;
static unsigned model_get(volatile unsigned *p)
{
    const u64 at = (u64)p - ARBITER;
    if (at & 3 || at >= 0xc0000 + 0x20 * CHANNELS) { printf("read of %llx\n", at); exit(4); }
    if (at == 0) return chip.version;
    if (at == 4) return 0xabcd0000 | CHANNELS;
    if (at >= 0x3000 && at < 0x3000 + 4 * CHANNELS) return at == 0x3000 + 4 * MINE ? 0x80000000 | BLOCK_IS : 0x100 + (u32)at;
    if (at == 0xc0000 + 0x20 * MINE + 8) return chip.dead ? 0 : chip.status;
    if (at == 0xc0000 + 0x20 * MINE + 24) {
        const u8 now_ = chip.reg[chip.asked]; const u8 says_ = chip.late ? chip.before : now_;
        chip.late = 0; chip.before = now_; return 0x5a5a5a00 | says_;
    }
    printf("read of %llx\n", at); exit(4);
}
static void model_put(volatile unsigned *p, unsigned v)
{
    if ((u64)p - ARBITER != 0xc0000 + 0x20 * MINE || (v & ~0xff0u) != 1u << 27) { printf("write of %x to %llx\n", v, (u64)p - ARBITER); exit(4); }
    chip.asked = v >> 4 & 255; chip.writes++;
}
static void check_mark(void)
{
    const struct settings s = {.pmic = ARBITER, .mark = BLOCK_IS << 8 | 0xb0}, none = {.mark = s.mark}, zero = {.pmic = ARBITER};
#define SAYS(want) do { if (marked(&s) != (want)) { printf("line %d: the mark is read wrongly\n", __LINE__); exit(5); } } while (0)
    chip.version = 0x80500000; chip.status = 1;
    SAYS(0);
    chip.reg[0xb0] = 0x44; SAYS(0);
    chip.reg[0xb1] = 0xbb; SAYS(1);
    if (marked(&none) || marked(&zero)) exit(5);
    chip.late = 1; chip.before = 0x17; SAYS(1);
    chip.reg[0xb0] = 0xff; chip.reg[0xb1] = 0xff; SAYS(0);
    chip.reg[0xb0] = 0x44; chip.reg[0xb1] = 0xbb; chip.status = 3; SAYS(0);
    chip.status = 1; chip.dead = 1; const u64 t = now(); SAYS(0); if (now() - t > 50 * ticks_per_ms()) exit(6);
    chip.dead = 0; chip.version = 0x70000000; SAYS(0);
    chip.version = 0x80500000;
    // Whole starts: the mark chooses Android, stays, and one press goes to macOS all the same. The pin is let go after 0.1 s by let_go().
}

static u8 *load(const char *path, long *n)
{
    FILE *f = fopen(path, "rb");
    if (!f || fseek(f, 0, SEEK_END) || (*n = ftell(f)) < 48 || *n > 0x1000000) exit(2);
    rewind(f);
    u8 *p = malloc(*n); if (!p || fread(p, 1, *n, f) != (size_t)*n) exit(2);
    if (be((u32 *)p + 1) > (u64)*n) exit(2);
    fclose(f); return p;
}
static void put(u8 *t, long n, u64 to) { for (long i = 0; i + 8 <= n; i++) if (!memcmp(t + i, "@SPLASHB", 8)) for (int k = 0; k < 8; k++) t[i + k] = to >> (56 - 8 * k); }

static int says(const u8 *t, long n, u64 at) { for (long i = 0; i + 8 <= n; i++) { u64 v = 0; for (int k = 0; k < 8; k++) v = v << 8 | t[i + k]; if (v == at) return 1; } return 0; }

static void *let_go(void *pin) { usleep(100000); ((volatile u32 *)pin)[1] = 1; return 0; }

int main(int argc, char **argv)
{
    if (argc < 2) return 2;
    u8 *fb = aligned_alloc(4096, (size_t)STRIDE * PANEL_HEIGHT + 4096 - (size_t)STRIDE * PANEL_HEIGHT % 4096); long n = 0; u8 *good = 0;
    if (!fb) return 2;
    for (int i = 1; i < argc; i++) {
        long m; u8 *t = load(argv[i], &m); put(t, m, (u64)fb);
        printf("%s\n", splash_is_at((u32 *)t, (u64)fb) ? "found" : "not found");
        if (i == 1) { good = t; n = m; } else free(t);
    }
    srandom(7);
    long found = 0;
    for (int round = 0; round < 200000 && n < 100000; round++) {
        const long cut = random() % 4 ? n : 48 + random() % (n - 47); u8 *t = malloc(cut); memcpy(t, good, cut);    // the file may end anywhere behind the head
        if (cut < n && random() % 2) { t[4] = cut >> 24; t[5] = cut >> 16; t[6] = cut >> 8; t[7] = cut; }
        else if (cut < n) { free(t); continue; }
        static const u8 some[] = {0, 1, 2, 3, 4, 9, 127, 128, 255};
        for (int k = random() % 6; k > 0; k--) { const long at = random() % cut; if (at < 4 || at > 7) t[at] = random() % 2 ? some[random() % sizeof some] : random(); }
        for (int other = 0; other < 2; other++) {                   // damage can turn one address into another: "found" is right only if the tree says it
            const u64 asked = (u64)fb + 0x100000 * other;
            if (!splash_is_at((u32 *)t, asked)) continue;
            if (!says(t, cut, asked)) { printf("round %d: found %llx, but the tree does not say so\n", round, asked); return 3; }
            found += !other;
        }
        free(t);
    }
    u32 pin[2] = {3, 1}; u64 counter[8] __attribute__((aligned(64))) = {0}; int android = 0;
    for (u32 round = 0; round < 6; round++) {
        struct settings s = {.window = (const u32[]){0, 1, 60, 60, 60, 1}[round], .hold = round == 3 ? 55 : 1000, .total = 1000, .limit = 3, .key = (u64)pin, .counter = (u64)counter, .fb = (u64)fb};
        pin[1] = round >= 2 && round <= 4 ? 0 : 1; pthread_t finger;      // held in rounds 2 and 3; in round 4 let go after 0.1 s: the other card
        if (round == 4) pthread_create(&finger, 0, let_go, pin);
        android += menu((u32 *)good, &s, now());
        if (round == 4) pthread_join(finger, 0);
    }
    const u64 after = counter[1];
    if (android != 2 || counter[0] != 0x54524154534e5855 || after != (1 | (u64)~1u << 32)) {
        puts("unexpected selection or crash counter after six starts"); return 5;
    }
    check_mark();
    struct settings s = {.window = 60, .hold = 1000, .total = 1000, .limit = 3, .key = (u64)pin, .counter = (u64)counter, .pmic = ARBITER, .mark = BLOCK_IS << 8 | 0xb0};
    pin[1] = 1; memset(counter, 0, sizeof counter);
    for (int twice = 0; twice < 2; twice++) if (menu(0, &s, now()) != ANDROID_STARTS) { puts("the mark did not bring Android"); return 5; }
    pin[1] = 0; pthread_t finger; pthread_create(&finger, 0, let_go, pin);
    if (menu(0, &s, now()) != MACOS_STARTS) { puts("no way past the mark"); return 5; }
    pthread_join(finger, 0); chip.reg[0xb0] = 0;
    if (menu(0, &s, now()) != MACOS_STARTS) { puts("Android without a mark"); return 5; }
    chip.reg[0xb0] = 0x44; pin[0] = 0x203;
    if (menu(0, &s, now()) != MACOS_STARTS) { puts("the mark without a key"); return 5; }
    printf("%ld of the damaged trees still name the panel, Android %d times, count %u\n", found, android, (u32)after);
    free(good);
    free(fb);
    return 0;
}

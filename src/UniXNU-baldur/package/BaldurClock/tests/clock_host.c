/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test of ClockMath.h and Ext4Lite.h.
 *   cc -Wall -Wextra -fsanitize=address,undefined -o clock_host clock_host.c && ./clock_host [directory with <block>.bin files]
 * Without a directory the file system test uses a small volume built here. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../ClockMath.h"
#include "../Ext4Lite.h"

static void put16(uint8_t *p, uint32_t v) {p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);}
static void put32(uint8_t *p, uint32_t v) {put16(p, v); put16(p + 2, v >> 16);}

#define MODEL_BLOCKS 64u
static uint8_t model[MODEL_BLOCKS][E4_BLOCK];
static int modelRead(void *context, uint64_t block, uint8_t *destination)
{
    (void)context;
    if (block >= MODEL_BLOCKS) return 0;
    memcpy(destination, model[block], E4_BLOCK);
    return 1;
}
static int fileRead(void *context, uint64_t block, uint8_t *destination)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/%llu.bin", (const char *)context, (unsigned long long)block);
    FILE *f = fopen(path, "rb");
    if (!f) {printf("block %llu was not fetched\n", (unsigned long long)block); return 0;}
    const size_t got = fread(destination, 1, E4_BLOCK, f);
    fclose(f);
    return got == E4_BLOCK;
}
static uint8_t *modelInode(uint32_t number) {return model[4 + (number - 1) * 128 / E4_BLOCK] + (number - 1) * 128 % E4_BLOCK;}
static void modelExtent(uint8_t *node, uint32_t max, uint32_t logical, uint32_t length, uint32_t block)
{
    put16(node, 0xf30a); put16(node + 2, 1); put16(node + 4, max); put16(node + 6, 0);
    put32(node + 12, logical); put16(node + 16, length); put16(node + 18, 0); put32(node + 20, block);
}
static uint32_t modelEntry(uint8_t *block, uint32_t at, uint32_t inode, const char *name, uint32_t size)
{
    put32(block + at, inode); put16(block + at + 4, size); block[at + 6] = (uint8_t)strlen(name); block[at + 7] = 2;
    memcpy(block + at + 8, name, strlen(name));
    return at + size;
}
/* root (2) -> time (12) -> ats_2 (13, behind one index level) */
static void buildModel(void)
{
    memset(model, 0, sizeof model);
    uint8_t *s = model[0] + 1024;
    put32(s, 256); put32(s + 4, MODEL_BLOCKS); put32(s + 0x18, 2); put32(s + 0x28, 256); put16(s + 0x38, 0xef53); put32(s + 0x4c, 1);
    put16(s + 0x58, 128); put32(s + 0x60, 0x42);
    put32(model[1] + 8, 4);
    uint8_t *root = modelInode(2), *dir = modelInode(12), *file = modelInode(13);
    put16(root, 0x41ed); put32(root + 4, E4_BLOCK); put32(root + 0x20, 0x80000); modelExtent(root + 0x28, 4, 0, 1, 20);
    put16(dir, 0x41ed); put32(dir + 4, 2 * E4_BLOCK); put32(dir + 0x20, 0x80000); modelExtent(dir + 0x28, 4, 0, 2, 21);
    put16(file, 0x8180); put32(file + 4, 8); put32(file + 0x10, 1797924119u); put32(file + 0x20, 0x80000);
    put16(file + 0x28, 0xf30a); put16(file + 0x2a, 1); put16(file + 0x2c, 4); put16(file + 0x2e, 1);        /* depth 1 */
    put32(file + 0x34, 0); put32(file + 0x38, 30); put16(file + 0x3c, 0);
    modelExtent(model[30], 340, 0, 1, 31);
    uint32_t at = modelEntry(model[20], 0, 2, ".", 12);
    at = modelEntry(model[20], at, 2, "..", 12);
    at = modelEntry(model[20], at, 14, "tim", 12);
    modelEntry(model[20], at, 12, "time", E4_BLOCK - at);
    modelEntry(model[21], 0, 0, "", E4_BLOCK);                                                            /* an empty first block */
    at = modelEntry(model[22], 0, 0, "ats_2", 16);                                                         /* a deleted entry */
    modelEntry(model[22], at, 13, "ats_2", E4_BLOCK - at);
    static const uint8_t data[8] = {0x79, 0x16, 0x9f, 0x9c, 0xa2, 0x01, 0, 0};
    memcpy(model[31], data, 8);
}
static int load(int (*read)(void *, uint64_t, uint8_t *), void *context, uint64_t blocks, int64_t *offset, uint32_t *mtime, uint8_t *dirty)
{
    uint8_t buffer[E4_BLOCK], bytes[8] = {0};
    struct e4_volume v = {0};
    v.read = read; v.context = context; v.buffer = buffer; v.blocks = blocks;
    const int result = e4_read_file(&v, "time", "ats_2", bytes, 8, mtime);
    *offset = (int64_t)(e4_u32(bytes) | (uint64_t)e4_u32(bytes + 4) << 32);
    *dirty = v.dirty;
    return result;
}

int main(int argc, char **argv)
{
    int64_t now = 0, offset = 0;
    uint32_t mtime = 0;
    uint8_t dirty = 0;

    /* The values of 2026-12-22: Android stored 1797924001401 ms at 1797924119, when the counter stood at 117. */
    struct baldur_clock_sample android = {1797924001401ll, 1797924119000ll}, image = {1797924000987ll, 1797927411000ll};
    assert(baldur_clock_evaluate(&android, 3411, &now) == BALDUR_CLOCK_FITS && now == 1797927412401ll);
    assert(baldur_clock_evaluate(&image, 3411, &now) == BALDUR_CLOCK_FITS && now == 1797927411987ll);
    /* A forced restart: the counter is small again. Both give a lower bound, the later sample the better one. */
    assert(baldur_clock_evaluate(&android, 40, &now) == BALDUR_CLOCK_RESTARTED && now == 1797924159000ll);
    assert(baldur_clock_evaluate(&image, 40, &now) == BALDUR_CLOCK_RESTARTED && now == 1797927451000ll);
    /* The counter has passed the old point: not noticed for Android's sample, and still not later than the truth. */
    assert(baldur_clock_evaluate(&android, 500, &now) == BALDUR_CLOCK_FITS && now == 1797924501401ll);
    /* A few seconds of rounding are not a restart. */
    assert(baldur_clock_evaluate(&image, 3407, &now) == BALDUR_CLOCK_FITS);
    /* Without a time of learning (the boot argument) the sum is taken as it is; nonsense is refused. */
    struct baldur_clock_sample argument = {1797924001000ll, 0}, none = {0, 0}, early = {1000, 0}, late = {kBaldurClockLatestMs - 1000, 0};
    assert(baldur_clock_evaluate(&argument, 0, &now) == BALDUR_CLOCK_FITS && now == 1797924001000ll);
    now = -7;
    assert(!baldur_clock_evaluate(&none, 100, &now) && !baldur_clock_evaluate(&early, 100, &now) && !baldur_clock_evaluate(&late, 100, &now));
    assert(!baldur_clock_evaluate(&none, UINT32_MAX, &now) && now == -7);

    buildModel();
    assert(load(modelRead, NULL, MODEL_BLOCKS, &offset, &mtime, &dirty) == E4_OK);
    assert(offset == 1797924001401ll && mtime == 1797924119u && !dirty);
    put32(model[0] + 1024 + 0x60, 0x46);
    assert(load(modelRead, NULL, MODEL_BLOCKS, &offset, &mtime, &dirty) == E4_OK && dirty);
    put32(model[0] + 1024 + 0x60, 0x8046);                                                                /* inline data */
    assert(load(modelRead, NULL, MODEL_BLOCKS, &offset, &mtime, &dirty) == E4_UNSUPPORTED);
    buildModel();
    assert(load(modelRead, NULL, 31, &offset, &mtime, &dirty) == E4_READ);                                 /* pointer outside */

    /* Damaged volumes must end with an error or a value, never with a wild access or an endless loop. */
    srand(1);
    unsigned good = 0;
    for (unsigned round = 0; round < 400000; ++round) {
        static const uint8_t where[] = {0, 1, 4, 4, 20, 21, 22, 30};
        const unsigned block = where[rand() % 8], at = block == 4 ? 128 + (unsigned)rand() % (12 * 128) : block == 0 ? 1024 + (unsigned)rand() % 256 :
                               (unsigned)rand() % 64;
        const uint8_t old = model[block][at];
        model[block][at] = (uint8_t)rand();
        good += load(modelRead, NULL, MODEL_BLOCKS, &offset, &mtime, &dirty) == E4_OK;
        if (rand() % 4) model[block][at] = old;
        else buildModel();
    }
    printf("damaged volumes: 400000 rounds, %u still readable\n", good);

    if (argc > 1) {
        const int result = load(fileRead, argv[1], 8192, &offset, &mtime, &dirty);
        printf("real blocks: result %d offset %lld ms stored %u dirty %u\n", result, (long long)offset, mtime, dirty);
        assert(result == E4_OK);
    }
    puts("clock_host: ok");
    return 0;
}

/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The storage driver's two functions on copies of the tablet's partitions, for the tests. The numbers are this tablet's table. */
#ifndef PARTITIONS_H
#define PARTITIONS_H
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#ifdef __cplusplus
extern "C" {
#endif
static FILE *gpt, *modem[2];
static const uint64_t kFirst[2] = {5638, 375566}, kBlocks = 89600;
static int missing = -1, unready, failEvery; static long reads;

int native_ufs_part_find(const char *name, uint32_t *lun, uint64_t *first, uint64_t *blocks)
{
    if (unready) return 0;
    for (int s = 0; s < 2; ++s)
        if (!strcmp(name, s ? "modem_b" : "modem_a") && missing != s) {*lun = 4; *first = kFirst[s]; *blocks = kBlocks; return 1;}
    if (!strcmp(name, "boot_b")) {*lun = 4; *first = 489006; *blocks = 24576; return 1;}
    return 0;
}
int native_ufs_part_read(uint32_t lun, uint64_t lba, uint32_t blocks, void *to)
{
    if (lun != 4 || (failEvery && ++reads % failEvery == 0)) return 0;
    FILE *f = NULL; uint64_t at = lba;
    if (lba + blocks <= 16) f = gpt;
    for (int s = 0; s < 2; ++s) if (lba >= kFirst[s] && lba + blocks <= kFirst[s] + kBlocks) {f = modem[s]; at = lba - kFirst[s];}
    if (!f) {printf("FAILED: read outside: %llu + %u\n", (unsigned long long)lba, blocks); return 0;}
    return !fseeko(f, (off_t)(at * 4096), SEEK_SET) && fread(to, 4096, blocks, f) == blocks;
}
static inline int partitions(const char *table, const char *a, const char *b)
{
    gpt = fopen(table, "rb"); modem[0] = fopen(a, "rb"); modem[1] = fopen(b, "rb");
    return gpt && modem[0] && modem[1];
}
#ifdef __cplusplus
}
#endif
#endif

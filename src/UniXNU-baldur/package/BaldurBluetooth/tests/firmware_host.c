/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Host test of BtFat.c and BtFirmware.c on a dump of the tablet's own flash (LUN 4: bluetooth_a/b and modem_a/b), the files compared with
 * copies that Android's file system gave. Both are private and not in this repository:
 *   cc -std=c17 -Wall -Wextra -Werror -I.. firmware_host.c ../BtFat.c ../BtFirmware.c -o firmware_host
 *   ./firmware_host sde.img bluetooth-fw/ */
#include "kernel_shim.h"
#include "../BtFat.h"
#include "../BtFirmware.h"
#include <assert.h>
#include <dirent.h>

static FILE *image;
static int hideB, failRead;   /* faults: the b slots missing; every read from this one on fails (0: none) */
static int reads;

int native_ufs_part_find(const char *name, uint32_t *lun, uint64_t *first, uint64_t *blocks)
{
    static uint8_t sector[4096];
    const size_t n = strlen(name);
    if (hideB && name[n - 1] == 'b') return 0;
    if (fseeko(image, 2 * 4096, SEEK_SET)) return 0;   /* the entry array starts at block 2 on this disk */
    for (unsigned i = 0; i < 256; ++i) {
        if (i % 32 == 0 && fread(sector, 1, sizeof sector, image) != sizeof sector) return 0;
        const uint8_t *e = sector + (i % 32) * 128;
        size_t k = 0;
        while (k < n && e[56 + 2 * k] == (uint8_t)name[k] && !e[57 + 2 * k]) ++k;
        if (k != n || e[56 + 2 * n]) continue;
        uint64_t last;
        memcpy(first, e + 32, 8);
        memcpy(&last, e + 40, 8);
        *lun = 4;
        *blocks = last - *first + 1;
        return 1;
    }
    return 0;
}
int native_ufs_part_read(uint32_t lun, uint64_t lba, uint32_t blocks, void *dst)
{
    ++reads;
    if (failRead && reads >= failRead) return 0;
    if (lun != 4 || fseeko(image, (off_t)lba * 4096, SEEK_SET)) return 0;
    return fread(dst, 4096, blocks, image) == blocks;
}

static void compare(const char *folder, const char *name)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", folder, name);
    FILE *f = fopen(path, "rb");
    assert(f);
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    rewind(f);
    uint8_t *want = malloc((size_t)size), *data;
    assert(want && fread(want, 1, (size_t)size, f) == (size_t)size);
    fclose(f);
    uint32_t bytes = 0;
    const char *from = NULL;
    const int rc = baldur_bluetooth_fw_load(name, 512 * 1024, &data, &bytes, &from);
    printf("%-22s %7ld bytes: %s from %s\n", name, size, baldur_bluetooth_fw_error(rc), from);
    assert(!rc && bytes == (uint32_t)size && !memcmp(data, want, bytes));
    baldur_bluetooth_fw_free(data, bytes);
    free(want);
}

/* A small FAT12 volume of 512-byte sectors made here: a file whose chain crosses sectors of the table and jumps, and damaged chains. */
static uint8_t small[512 * 1000];
static int smallRead(void *c, uint64_t at, void *to, size_t n)
{
    (void)c;
    memcpy(to, small + at, n);
    return 0;
}
static void set12(unsigned cluster, unsigned value)
{
    uint8_t *e = small + 512 + cluster * 3 / 2;
    if (cluster & 1) e[0] = (uint8_t)((e[0] & 0x0f) | value << 4), e[1] = (uint8_t)(value >> 4);
    else e[0] = (uint8_t)value, e[1] = (uint8_t)((e[1] & 0xf0) | value >> 8);
}
static void fat12(void)
{
    memset(small, 0, sizeof small);
    uint8_t *b = small;
    b[11] = 0, b[12] = 2, b[13] = 1, b[14] = 1, b[16] = 1, b[17] = 16, b[19] = 1000 & 255, b[20] = 1000 >> 8, b[22] = 3;
    b[510] = 0x55, b[511] = 0xaa;
    uint8_t *d = small + 4 * 512;
    memcpy(d, "TEST    BIN", 11);
    d[26] = 2;
    const unsigned chain[] = {2, 3, 340, 341, 342, 5, 682, 683};   /* 341 and 682: entries across two sectors of the table */
    const unsigned n = sizeof chain / sizeof *chain;
    for (unsigned i = 0; i < n; ++i) {
        set12(chain[i], i + 1 < n ? chain[i + 1] : 0xfff);
        memset(small + (5 + chain[i] - 2) * 512, (int)(0xa0 + i), 512);
    }
    const uint32_t size = n * 512 - 100;
    memcpy(d + 28, &size, 4);
    BtFatVolume v;
    BtFatFile f;
    static uint8_t out[4096];
    assert(baldur_bluetooth_fat_mount(&v, sizeof small, smallRead, NULL) == BtFatOk && v.bits == 12);
    assert(baldur_bluetooth_fat_open(&v, "test.bin", &f) == BtFatOk && f.size == size);
    assert(baldur_bluetooth_fat_read(&v, &f, 0, out, size) == BtFatOk);
    for (uint32_t i = 0; i < size; ++i) assert(out[i] == 0xa0 + i / 512);
    assert(baldur_bluetooth_fat_read(&v, &f, 1500, out, 700) == BtFatOk && out[0] == 0xa2 && out[699] == 0xa4);
    assert(baldur_bluetooth_fat_read(&v, &f, size - 1, out, 2) == BtFatRange);
    assert(baldur_bluetooth_fat_open(&v, "none.bin", &f) == BtFatNotFound);
    assert(baldur_bluetooth_fat_open(&v, "test.bin", &f) == BtFatOk);
    set12(341, 2);   /* a loop: ends all the same, by the file's size or an error */
    v.cached_sector = UINT64_MAX;
    const int looped = baldur_bluetooth_fat_read(&v, &f, 0, out, size);
    set12(341, 0xff7);   /* a bad cluster in the chain */
    v.cached_sector = UINT64_MAX;
    assert(baldur_bluetooth_fat_read(&v, &f, 0, out, size) == BtFatDamaged);
    small[22] = 1;   /* a table too small for its clusters */
    assert(baldur_bluetooth_fat_mount(&v, sizeof small, smallRead, NULL) == BtFatNotFat);
    printf("FAT12 of 512-byte sectors: ok (loop: %d)\n", looped);
}

int main(int argc, char **argv)
{
    fat12();
    if (argc < 3) {
        printf("no flash dump given: only the made-up volume was tested\n");
        return 0;
    }
    image = fopen(argv[1], "rb");
    assert(image);
    const char *partition = NULL;
    assert(baldur_bluetooth_fw_open(&partition) == BtFwOk && !strcmp(partition, "bluetooth_b"));
    DIR *dir = opendir(argv[2]);
    assert(dir);
    unsigned files = 0;
    for (struct dirent *e; (e = readdir(dir));)
        if (e->d_name[0] != '.') compare(argv[2], e->d_name), ++files;
    closedir(dir);
    uint8_t *data;
    uint32_t bytes;
    const char *from;
    assert(baldur_bluetooth_fw_load("brhbtnv20.b99", 512 * 1024, &data, &bytes, &from) == BtFwNotFound);
    assert(baldur_bluetooth_fw_load("../fstab", 512 * 1024, &data, &bytes, &from) == BtFwNotFound);
    assert(baldur_bluetooth_fw_load("brhbtfw20.mbn", 1000, &data, &bytes, &from) == BtFwTooLarge);
    failRead = reads + 3;
    assert(baldur_bluetooth_fw_load("brhbtfw20.mbn", 512 * 1024, &data, &bytes, &from) == BtFwReadError);
    failRead = 0;
    baldur_bluetooth_fw_close();
    hideB = 1;   /* the other slot */
    assert(baldur_bluetooth_fw_open(&partition) == BtFwOk && !strcmp(partition, "bluetooth_a"));
    assert(baldur_bluetooth_fw_load("brhbtfw20.tlv", 512 * 1024, &data, &bytes, &from) == BtFwOk);
    baldur_bluetooth_fw_free(data, bytes);
    assert(baldur_bluetooth_fw_load("tmel_peach_20.elf", 512 * 1024, &data, &bytes, &from) == BtFwOk && !strcmp(from, "modem_a"));
    baldur_bluetooth_fw_free(data, bytes);
    baldur_bluetooth_fw_close();
    printf("firmware: %u files equal, both slots, errors as expected\n", files);
    return 0;
}

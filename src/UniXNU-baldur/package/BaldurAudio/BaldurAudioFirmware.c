/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* From iceland's IcelandAdspFirmware.c (UniXNU-iceland, itself UniXNU-sheng's modem partition reader): the block cache and the split image.
 * New here: the active slot is taken from the partition table instead of always trying modem_a first, there is no file system path, and
 * every image closes. The volume and its files are treated as untrusted (FatVolume.c, QcomMdt.c check every number). */
#include "BaldurAudioFirmware.h"
#include "FatVolume.h"
#include "QcomMdt.h"
#include <string.h>
#ifdef BALDUR_AUDIO_HOST
#include <stdlib.h>
#define IOMalloc(bytes) malloc(bytes)
#define IOFree(address, bytes) free(address)
#else
#include <IOKit/IOLib.h>
#endif

/* package/ShengUfs/NativeUfs.cpp: 1 on success, 0 when the storage is not ready, the name is unknown or the read failed. */
extern int native_ufs_part_find(const char *name, uint32_t *lun, uint64_t *first, uint64_t *blocks);
extern int native_ufs_part_read(uint32_t lun, uint64_t lba, uint32_t blocks, void *to);

#define BLOCK 4096u

struct BaldurAudioFw {
    uint32_t lun;
    uint64_t first, blocks, cached;                     /* cached: block number in the partition, UINT64_MAX none */
    FatVolume volume;
    uint8_t block[BLOCK];
};

struct BaldurAudioImage {
    BaldurAudioFw *fw;
    QcomMdtSplit split;
    FatFile piece[QCOM_MDT_MAX_SEGMENTS];
};

static uint64_t le64(const uint8_t *p) {uint64_t v = 0; for (unsigned i = 8; i--;) v = v << 8 | p[i]; return v;}
static uint32_t le32(const uint8_t *p) {return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;}

/* Partition table entry: UTF-16 name at 56, attributes at 48. Qualcomm's boot loader keeps the slot state in the attributes of boot_a and
 * boot_b: bits 48-49 priority, 50 active, 51-53 retries, 54 successful, 55 unbootable. */
unsigned baldur_audio_fw_active_slot(void)
{
    uint32_t lun = 0;
    uint64_t first = 0, blocks = 0, seen[2] = {0, 0};
    unsigned found = 0;
    if (!native_ufs_part_find("boot_b", &lun, &first, &blocks)) return 0;
    uint8_t *b = (uint8_t *)IOMalloc(BLOCK);
    if (!b) return 0;
    if (native_ufs_part_read(lun, 1, 1, b) && !memcmp(b, "EFI PART", 8)) {
        const uint64_t table = le64(b + 72);
        const uint32_t count = le32(b + 80), size = le32(b + 84);
        if (size >= 128 && size <= BLOCK && !(BLOCK % size) && count <= 512) {
            for (uint32_t i = 0; i < count; ++i) {
                const uint32_t at = i * size;
                if (!(at % BLOCK) && !native_ufs_part_read(lun, table + at / BLOCK, 1, b)) break;
                const uint8_t *e = b + at % BLOCK;
                static const char name[5] = {'b', 'o', 'o', 't', '_'};
                unsigned n = 0;
                while (n < 5 && e[56 + 2 * n] == (uint8_t)name[n] && !e[57 + 2 * n]) ++n;
                if (n < 5 || e[67] || e[68] || e[69] || (e[66] != 'a' && e[66] != 'b')) continue;
                seen[e[66] - 'a'] = le64(e + 48);
                found |= 1u << (e[66] - 'a');
            }
        }
    }
    IOFree(b, BLOCK);
    if (found != 3) return 0;
    const unsigned a = (unsigned)(seen[0] >> 50) & 1, other = (unsigned)(seen[1] >> 50) & 1;
    return a == other ? 0 : a ? 1 : 2;
}

static int partRead(void *context, uint64_t offset, void *to, size_t length)
{
    BaldurAudioFw *fw = (BaldurAudioFw *)context;
    uint8_t *out = (uint8_t *)to;
    if (offset > fw->blocks * BLOCK || length > fw->blocks * BLOCK - offset) return -1;
    while (length) {
        const uint64_t lba = offset / BLOCK;
        const size_t within = (size_t)(offset % BLOCK);
        size_t take;
        if (!within && length >= BLOCK) {
            const uint32_t n = length / BLOCK > 64 ? 64u : (uint32_t)(length / BLOCK);
            if (!native_ufs_part_read(fw->lun, fw->first + lba, n, out)) return -1;
            take = (size_t)n * BLOCK;
        } else {
            if (fw->cached != lba) {
                fw->cached = UINT64_MAX;
                if (!native_ufs_part_read(fw->lun, fw->first + lba, 1, fw->block)) return -1;
                fw->cached = lba;
            }
            take = BLOCK - within < length ? BLOCK - within : length;
            memcpy(out, fw->block + within, take);
        }
        out += take; offset += take; length -= take;
    }
    return 0;
}

int baldur_audio_fw_open(unsigned slot, BaldurAudioFw **result, unsigned *used)
{
    static const char *const names[2] = {"modem_a", "modem_b"};
    *result = 0; *used = 0;
    BaldurAudioFw *fw = (BaldurAudioFw *)IOMalloc(sizeof *fw);
    if (!fw) return BaldurFwMemory;
    unsigned want = slot;
    if (!want) want = baldur_audio_fw_active_slot();
    if (!want) want = 2;
    int rc = BaldurFwNoPartition;
    for (unsigned attempt = 0; attempt < (slot ? 1u : 2u) && rc; ++attempt) {
        const unsigned s = attempt ? 3 - want : want;
        memset(fw, 0, sizeof *fw);
        fw->cached = UINT64_MAX;
        if (!native_ufs_part_find(names[s - 1], &fw->lun, &fw->first, &fw->blocks) || !fw->blocks || fw->blocks > 0x1000000) continue;
        rc = fat_mount(&fw->volume, fw->blocks * BLOCK, partRead, fw) ? BaldurFwNotFat : BaldurFwOk;
        *used = s;
    }
    if (rc) {IOFree(fw, sizeof *fw); return rc;}
    *result = fw;
    return BaldurFwOk;
}

void baldur_audio_fw_close(BaldurAudioFw *fw)
{
    if (fw) IOFree(fw, sizeof *fw);
}

static int pieceRead(void *context, unsigned piece, uint64_t offset, void *to, size_t length)
{
    BaldurAudioImage *m = (BaldurAudioImage *)context;
    return fat_read(&m->fw->volume, &m->piece[piece], offset, to, length);
}

static void pieceName(char *out, const char *name, unsigned piece)     /* image/NAME.bNN */
{
    unsigned n = 0;
    for (const char *p = "image/"; *p;) out[n++] = *p++;
    while (*name && n < 24) out[n++] = *name++;
    out[n++] = '.'; out[n++] = 'b'; out[n++] = (char)('0' + piece / 10 % 10); out[n++] = (char)('0' + piece % 10); out[n] = 0;
}

int baldur_audio_fw_image(BaldurAudioFw *fw, const char *name, BaldurAudioImage **result, uint64_t *bytes)
{
    char path[32];
    FatFile headers;
    *result = 0; *bytes = 0;
    pieceName(path, name, 0);
    const int found = fat_open(&fw->volume, path, &headers);
    if (found) return found == FatNotFound ? BaldurFwNoFile : BaldurFwRead;
    if (headers.size < 52 || headers.size > 0x10000) return BaldurFwDamaged;
    BaldurAudioImage *m = (BaldurAudioImage *)IOMalloc(sizeof *m);
    uint8_t *b = (uint8_t *)IOMalloc(headers.size);
    int rc = m && b ? BaldurFwOk : BaldurFwMemory;
    if (m) memset(m, 0, sizeof *m);
    if (!rc && fat_read(&fw->volume, &headers, 0, b, headers.size)) rc = BaldurFwRead;
    if (!rc && qcom_mdt_split(&m->split, b, headers.size)) rc = BaldurFwDamaged;
    for (unsigned i = 0; !rc && i < m->split.count; ++i) {
        if (!m->split.piece[i].size) continue;
        pieceName(path, name, i);
        if (fat_open(&fw->volume, path, &m->piece[i])) rc = BaldurFwNoFile;
        else if (m->piece[i].directory || m->piece[i].size < m->split.piece[i].size) rc = BaldurFwDamaged;
    }
    if (b) IOFree(b, headers.size);
    if (rc) {if (m) IOFree(m, sizeof *m); return rc;}
    m->fw = fw;
    *result = m;
    *bytes = m->split.size;
    return BaldurFwOk;
}

void baldur_audio_fw_image_close(BaldurAudioImage *m)
{
    if (m) IOFree(m, sizeof *m);
}

int baldur_audio_fw_read(void *image, uint64_t offset, void *to, size_t length)
{
    BaldurAudioImage *m = (BaldurAudioImage *)image;
    return qcom_mdt_split_read(&m->split, pieceRead, m, offset, to, length);
}

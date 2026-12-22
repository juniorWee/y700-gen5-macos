/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Origin: package/BaldurQcom/FatVolume.{h,c} (UniXNU-sheng; UPSTREAM), with FAT12 added and other names: this tablet's 8 MiB bluetooth_a/b
 * partitions are FAT12 volumes, which that reader refuses.
 * A read-only FAT12/FAT16/FAT32 volume over a byte read callback: enough to find a file by its long or short (8.3) name in a directory path and read
 * any range of it. Used to take the device's own firmware files from its firmware partition in place. No allocation: the one sector of
 * the allocation table in use is cached in the volume. The volume's metadata is untrusted: every cluster number and chain is bounds
 * checked and every chain walk is bounded, so a damaged volume gives an error, never a loop or a read outside the partition. */
#ifndef BALDUR_BT_FAT_H
#define BALDUR_BT_FAT_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* Reads length bytes at offset (from the partition start) into to; returns 0 on success. */
typedef int (*BtFatRead)(void *context, uint64_t offset, void *to, size_t length);

enum {
    BtFatOk = 0,
    BtFatReadError = -1,
    BtFatNotFat = -2,     /* no boot sector of a FAT volume */
    BtFatNotFound = -3,
    BtFatNotDirectory = -4,
    BtFatIsDirectory = -5,
    BtFatDamaged = -6,    /* a cluster chain leaves the volume, loops or is shorter than the file */
    BtFatRange = -7,      /* the read goes past the end of the file */
};

typedef struct {
    BtFatRead read;
    void *context;
    uint64_t size;                                    /* partition bytes */
    uint8_t fat32;                                    /* the root directory is a cluster chain */
    uint8_t bits;                                     /* of one entry of the allocation table: 12, 16 or 32 */
    uint32_t sector_bytes, cluster_bytes, clusters;   /* clusters: data clusters, numbered 2 .. clusters + 1 */
    uint64_t fat_offset, root_offset, data_offset;    /* bytes from the partition start; root_offset is FAT12/16 only */
    uint32_t root_entries, root_cluster;              /* root_entries: FAT12/16 fixed root; root_cluster: FAT32 */
    uint64_t cached_sector;                           /* UINT64_MAX: nothing cached */
    uint8_t sector[4096];
} BtFatVolume;

typedef struct {
    uint32_t first_cluster, size;
    uint8_t directory;
} BtFatFile;

int baldur_bluetooth_fat_mount(BtFatVolume *v, uint64_t size, BtFatRead read, void *context);
/* path: names separated by '/', each matched in any case against the long name, else the 8.3 name ("image/adsp.b00"). */
int baldur_bluetooth_fat_open(BtFatVolume *v, const char *path, BtFatFile *file);
int baldur_bluetooth_fat_read(BtFatVolume *v, const BtFatFile *file, uint64_t offset, void *to, size_t length);

#ifdef __cplusplus
}
#endif
#endif

/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Origin and purpose: BtFirmware.h. The GPT partitions come from the UFS driver in 4096-byte blocks, one block cached for the ends of a range;
 * BtFat.c over them. Called by the Bluetooth worker only: no lock. */
#ifdef KERNEL
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/fcntl.h>
#include <sys/kauth.h>
#include <sys/proc.h>
#include <sys/uio.h>
#include <sys/vnode.h>
#include <IOKit/IOLib.h>
#else
#include "tests/kernel_shim.h"
#endif
#include "BtFat.h"
#include "BtFirmware.h"

/* src/ShengUfs/NativeUfs.cpp: 1 when found or read, 0 when not (also while the host controller is not up). Read only. */
extern int native_ufs_part_find(const char *name, uint32_t *lun, uint64_t *first, uint64_t *blocks);
extern int native_ufs_part_read(uint32_t lun, uint64_t lba, uint32_t blocks, void *dst);

#define BLOCK 4096u

struct mounted {
    const char *name;
    uint32_t lun;
    uint64_t first, blocks;
    uint64_t cached;          /* the block in `block`; UINT64_MAX: none */
    uint8_t block[BLOCK];
    BtFatVolume volume;
};

static const char *const kBluetooth[] = {"bluetooth_b", "bluetooth_a"};
static const char *const kModem[] = {"modem_b", "modem_a"};
static struct mounted *gBluetooth, *gModem;

static int partition_read(void *context, uint64_t offset, void *to, size_t length)
{
    struct mounted *p = context;
    uint8_t *out = to;
    if (offset > p->blocks * BLOCK || length > p->blocks * BLOCK - offset) return -1;
    while (length) {
        const uint64_t lba = offset / BLOCK;
        const size_t within = (size_t)(offset % BLOCK);
        if (!within && length >= BLOCK) {
            const uint32_t n = length / BLOCK > 64 ? 64 : (uint32_t)(length / BLOCK);
            if (!native_ufs_part_read(p->lun, p->first + lba, n, out)) return -1;
            out += (size_t)n * BLOCK;
            offset += (uint64_t)n * BLOCK;
            length -= (size_t)n * BLOCK;
            continue;
        }
        if (p->cached != lba) {
            p->cached = UINT64_MAX;
            if (!native_ufs_part_read(p->lun, p->first + lba, 1, p->block)) return -1;
            p->cached = lba;
        }
        const size_t take = BLOCK - within < length ? BLOCK - within : length;
        memcpy(out, p->block + within, take);
        out += take;
        offset += take;
        length -= take;
    }
    return 0;
}

static int mount_first(const char *const names[2], struct mounted **out)
{
    if (*out) return BtFwOk;
    struct mounted *p = IOMallocType(struct mounted);
    if (!p) return BtFwNoMemory;
    int rc = BtFwNotReady;
    for (unsigned i = 0; i < 2; ++i) {
        if (!native_ufs_part_find(names[i], &p->lun, &p->first, &p->blocks) || !p->blocks || p->blocks > 0x1000000) continue;
        p->cached = UINT64_MAX;
        p->name = names[i];
        const int fat = baldur_bluetooth_fat_mount(&p->volume, p->blocks * BLOCK, partition_read, p);
        rc = fat == BtFatReadError ? BtFwReadError : fat ? BtFwNotFat : BtFwOk;
        IOLog("BALDUR Bluetooth: firmware partition %s: LUN %u, block %llu, %llu blocks: FAT%u, status %d\n", names[i], p->lun,
              (unsigned long long)p->first, (unsigned long long)p->blocks, fat ? 0u : (unsigned)p->volume.bits, fat);
        if (rc) continue;
        *out = p;
        return BtFwOk;
    }
    IOFreeType(p, struct mounted);
    return rc;
}

int baldur_bluetooth_fw_open(const char **partition)
{
    const int rc = mount_first(kBluetooth, &gBluetooth);
    if (!rc && partition) *partition = gBluetooth->name;
    return rc;
}

/* image/<name>, on the partition that holds files of this name. */
static int from_partition(const char *name, uint32_t max, uint8_t **data, uint32_t *bytes, const char **from)
{
    char path[64] = "image/";
    const int modem = !strncmp(name, "tmel_", 5);
    int rc = modem ? mount_first(kModem, &gModem) : mount_first(kBluetooth, &gBluetooth);
    if (rc) return rc;
    struct mounted *where = modem ? gModem : gBluetooth;
    BtFatFile file;
    strlcat(path, name, sizeof path);
    const int fat = baldur_bluetooth_fat_open(&where->volume, path, &file);
    if (fat) return fat == BtFatReadError ? BtFwReadError : BtFwNotFound;
    if (file.directory) return BtFwNotFound;
    if (!file.size || file.size > max) return BtFwTooLarge;
    uint8_t *buffer = IOMallocData(file.size);
    if (!buffer) return BtFwNoMemory;
    if (baldur_bluetooth_fat_read(&where->volume, &file, 0, buffer, file.size)) {
        IOFreeData(buffer, file.size);
        return BtFwReadError;
    }
    *data = buffer;
    *bytes = file.size;
    *from = where->name;
    return BtFwOk;
}

/* BALDUR_BT_FIRMWARE_FOLDER/<name>, on macOS's data volume. */
static int from_folder(const char *name, uint32_t max, uint8_t **data, uint32_t *bytes, const char **from)
{
#ifdef KERNEL
    char path[96] = BALDUR_BT_FIRMWARE_FOLDER "/";
    vfs_context_t ctx = vfs_context_kernel();
    vnode_t vp = NULLVP;
    int rc = BtFwNotFound;
    strlcat(path, name, sizeof path);
    if (vnode_open(path, FREAD, 0, 0, &vp, ctx) || !vp) return rc;
    struct vnode_attr va;
    VATTR_INIT(&va);
    VATTR_WANTED(&va, va_data_size);
    if (!vnode_getattr(vp, &va, ctx) && vnode_vtype(vp) == VREG) {
        rc = BtFwTooLarge;
        if (va.va_data_size && va.va_data_size <= max) {
            const uint32_t size = (uint32_t)va.va_data_size;
            uint8_t *buffer = IOMallocData(size);
            int resid = 0;
            rc = BtFwNoMemory;
            if (buffer) {
                rc = BtFwReadError;
                if (!vn_rdwr(UIO_READ, vp, (caddr_t)buffer, (int)size, 0, UIO_SYSSPACE, IO_NOAUTH, vfs_context_ucred(ctx), &resid,
                             vfs_context_proc(ctx)) && !resid) {
                    *data = buffer;
                    *bytes = size;
                    *from = BALDUR_BT_FIRMWARE_FOLDER;
                    rc = BtFwOk;
                } else {
                    IOFreeData(buffer, size);
                }
            }
        }
    }
    (void)vnode_close(vp, FREAD, ctx);
    return rc;
#else
    (void)name, (void)max, (void)data, (void)bytes, (void)from;
    return BtFwNotFound;
#endif
}

int baldur_bluetooth_fw_load(const char *name, uint32_t max, uint8_t **data, uint32_t *bytes, const char **from)
{
    if (!name || !data || !bytes || !from || strlen(name) > 32) return BtFwNotFound;
    *data = NULL;
    *bytes = 0;
    *from = "";
    for (const char *c = name; *c; ++c)
        if (*c == '/') return BtFwNotFound;
    const int rc = from_partition(name, max, data, bytes, from);
    if (!rc) return BtFwOk;
    return from_folder(name, max, data, bytes, from) ? rc : BtFwOk;
}

void baldur_bluetooth_fw_free(uint8_t *data, uint32_t bytes)
{
    if (data) IOFreeData(data, bytes);
}

void baldur_bluetooth_fw_close(void)
{
    if (gBluetooth) IOFreeType(gBluetooth, struct mounted);
    if (gModem) IOFreeType(gModem, struct mounted);
    gBluetooth = gModem = NULL;
}

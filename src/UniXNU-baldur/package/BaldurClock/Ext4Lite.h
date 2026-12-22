/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Just enough ext4 to read one small file from Android's "persist" partition: 4096-byte blocks, extents or direct blocks, linear
 * directories. It never writes, follows no pointer outside the partition, and every loop has a bound. Written for this driver from the
 * on-disk format description (kernel.org, "ext4 Data Structures and Algorithms"); tests/clock_host.c runs it on real blocks. */
#ifndef BALDUR_EXT4_LITE_H
#define BALDUR_EXT4_LITE_H
#include <stdint.h>
#include <string.h>

enum {
    E4_OK = 0,
    E4_READ = -1,                   /* the flash read failed, or a pointer left the partition */
    E4_NOT_EXT4 = -2,
    E4_UNSUPPORTED = -3,            /* a layout this reader does not know */
    E4_CORRUPT = -4,
    E4_NOT_FOUND = -5
};
#define E4_BLOCK 4096u

struct e4_volume {
    int (*read)(void *context, uint64_t block, uint8_t *destination);   /* one 4096-byte block of the partition, 1 on success */
    void *context;
    uint8_t *buffer;                /* E4_BLOCK bytes of work space */
    uint64_t blocks;                /* size of the partition */
    uint32_t inodes, inodes_per_group, inode_size, descriptor_size, first_block;
    uint8_t wide;                   /* 64-bit block numbers in the group descriptors */
    uint8_t dirty;                  /* mounted or not cleanly unmounted: the journal may hold newer data than what is read here */
};
struct e4_inode {
    uint32_t mode, flags, mtime;
    uint64_t size;
    uint8_t map[60];
};

static inline uint32_t e4_u16(const uint8_t *p) {return (uint32_t)p[0] | (uint32_t)p[1] << 8;}
static inline uint32_t e4_u32(const uint8_t *p) {return e4_u16(p) | e4_u16(p + 2) << 16;}

static inline int e4_block(struct e4_volume *v, uint64_t block)
{
    return block < v->blocks && v->read(v->context, block, v->buffer) == 1 ? E4_OK : E4_READ;
}

static inline int e4_open(struct e4_volume *v)
{
    const int result = e4_block(v, 0);
    if (result) return result;
    const uint8_t *s = v->buffer + 1024;
    if (e4_u16(s + 0x38) != 0xef53) return E4_NOT_EXT4;
    const uint32_t incompatible = e4_u32(s + 0x60);
    /* file types, recovery, extents, 64 bit, flexible groups, checksum seed; anything else changes what is read below */
    if (e4_u32(s + 0x18) != 2 || (incompatible & ~0x22c6u)) return E4_UNSUPPORTED;
    v->wide = (incompatible & 0x80u) != 0;
    v->dirty = (incompatible & 0x4u) != 0;
    v->inodes = e4_u32(s + 0x00);
    v->first_block = e4_u32(s + 0x14);
    v->inodes_per_group = e4_u32(s + 0x28);
    v->inode_size = e4_u32(s + 0x4c) ? e4_u16(s + 0x58) : 128;
    v->descriptor_size = v->wide ? e4_u16(s + 0xfe) : 32;
    if (!v->inodes || !v->inodes_per_group || v->first_block) return E4_CORRUPT;
    if (v->inode_size < 128 || v->inode_size > E4_BLOCK || (v->inode_size & (v->inode_size - 1))) return E4_CORRUPT;
    if (v->descriptor_size < (v->wide ? 64u : 32u) || v->descriptor_size > 1024 || (v->descriptor_size & (v->descriptor_size - 1))) return E4_CORRUPT;
    return E4_OK;
}

static inline int e4_read_inode(struct e4_volume *v, uint32_t number, struct e4_inode *out)
{
    if (!number || number > v->inodes) return E4_CORRUPT;
    const uint32_t group = (number - 1) / v->inodes_per_group, index = (number - 1) % v->inodes_per_group;
    const uint64_t descriptor = (uint64_t)group * v->descriptor_size;
    int result = e4_block(v, 1 + descriptor / E4_BLOCK);
    if (result) return result;
    const uint8_t *d = v->buffer + descriptor % E4_BLOCK;
    uint64_t table = e4_u32(d + 0x08);
    if (v->wide) table |= (uint64_t)e4_u32(d + 0x28) << 32;
    const uint64_t at = (uint64_t)index * v->inode_size;
    result = e4_block(v, table + at / E4_BLOCK);
    if (result) return result;
    const uint8_t *i = v->buffer + at % E4_BLOCK;
    out->mode = e4_u16(i + 0x00);
    out->size = e4_u32(i + 0x04) | (uint64_t)e4_u32(i + 0x6c) << 32;
    out->mtime = e4_u32(i + 0x10);
    out->flags = e4_u32(i + 0x20);
    memcpy(out->map, i + 0x28, sizeof out->map);
    return E4_OK;
}

/* Reads block "logical" of the inode into the work space. */
static inline int e4_read_data(struct e4_volume *v, const struct e4_inode *inode, uint32_t logical)
{
    if (!(inode->flags & 0x80000u)) {                                    /* block map: the twelve direct blocks are enough here */
        const uint32_t block = logical < 12 ? e4_u32(inode->map + 4 * logical) : 0;
        return block ? e4_block(v, block) : E4_UNSUPPORTED;
    }
    const uint8_t *node = inode->map;
    uint32_t room = 4;                                                   /* entries that fit into the node */
    for (unsigned level = 0; level < 6; ++level) {
        const uint32_t entries = e4_u16(node + 2), depth = e4_u16(node + 6);
        if (e4_u16(node) != 0xf30a || !entries || entries > room || depth > 5) return E4_CORRUPT;
        uint32_t chosen = entries;
        for (uint32_t k = 0; k < entries && e4_u32(node + 12 + 12 * k) <= logical; ++k) chosen = k;
        if (chosen == entries) return E4_NOT_FOUND;
        const uint8_t *e = node + 12 + 12 * chosen;
        if (!depth) {
            const uint32_t length = e4_u16(e + 4), within = logical - e4_u32(e);
            if (length > 32768 || within >= length) return E4_NOT_FOUND; /* a hole, or space not written yet */
            return e4_block(v, (e4_u32(e + 8) | (uint64_t)e4_u16(e + 6) << 32) + within);
        }
        const int result = e4_block(v, e4_u32(e + 4) | (uint64_t)e4_u16(e + 8) << 32);
        if (result) return result;
        node = v->buffer;
        room = (E4_BLOCK - 12) / 12;
    }
    return E4_CORRUPT;
}

static inline int e4_lookup(struct e4_volume *v, const struct e4_inode *directory, const char *name, uint32_t *number)
{
    const uint32_t length = (uint32_t)strlen(name);
    const uint64_t blocks = directory->size / E4_BLOCK;
    if ((directory->mode & 0xf000) != 0x4000) return E4_NOT_FOUND;
    for (uint32_t b = 0; b < blocks && b < 64; ++b) {
        const int result = e4_read_data(v, directory, b);
        if (result) return result;
        for (uint32_t at = 0; at + 8 <= E4_BLOCK;) {
            const uint8_t *e = v->buffer + at;
            const uint32_t size = e4_u16(e + 4), used = e[6];
            if (size < 8 || (size & 3) || at + size > E4_BLOCK || used + 8 > size) return E4_CORRUPT;
            if (e4_u32(e) && used == length && !memcmp(e + 8, name, length)) {
                *number = e4_u32(e);
                return E4_OK;
            }
            at += size;
        }
    }
    return E4_NOT_FOUND;
}

/* The first bytes of /directory/file. *mtime is the file's modification time in seconds. */
static inline int e4_read_file(struct e4_volume *v, const char *directory, const char *file, void *bytes, uint32_t wanted, uint32_t *mtime)
{
    struct e4_inode inode;
    uint32_t number = 2;                                                 /* the root directory */
    const char *const path[2] = {directory, file};
    int result = e4_open(v);
    if (!result) result = e4_read_inode(v, number, &inode);
    for (unsigned i = 0; i < 2 && !result; ++i) {
        result = e4_lookup(v, &inode, path[i], &number);
        if (!result) result = e4_read_inode(v, number, &inode);
    }
    if (result) return result;
    if ((inode.mode & 0xf000) != 0x8000 || inode.size < wanted || wanted > E4_BLOCK) return E4_CORRUPT;
    result = e4_read_data(v, &inode, 0);
    if (result) return result;
    memcpy(bytes, v->buffer, wanted);
    *mtime = inode.mtime;
    return E4_OK;
}
#endif

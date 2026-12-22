/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Written for this package from the file itself; the field names are those of Awinic's public driver (aw882xx_bin_parse.h). Layout, little
 * endian: header 0x50 bytes (id, project, customer, version, author, table bytes, entries, table offset, header version), a table of
 * 64-byte entries (type, chip name, channel, bus, address, profile, data type, bytes, offset, CRC-8), then one block per entry: a 60-byte
 * header (byte sum of what follows it, header version, data type, data version, data bytes, ui version, chip name, register bytes, value
 * bytes, bus address), a count and that many {u16 register, u16 value} pairs, the last one {0xff, 0} as the end mark. */
#include "BaldurAcf.h"

#define ACF_ID          0x0a15f908u
#define ACF_HEADER      0x50u
#define ACF_ENTRY       64u
#define ACF_BLOCK       64u             /* block header and count */
#define ACF_REGISTERS   4u              /* entry data type: one register block */
#define ACF_MUSIC       0u
#define ACF_END         0xffu

static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t le32(const uint8_t *p) { return (uint32_t)le16(p) | (uint32_t)le16(p + 2) << 16; }

static uint8_t crc8(const uint8_t *p, uint32_t n)
{
    uint8_t crc = 0;
    while (n--) {
        crc ^= *p++;
        for (unsigned bit = 0; bit < 8; ++bit) crc = (uint8_t)((crc & 1) ? (crc >> 1) ^ 0x8c : crc >> 1);
    }
    return crc;
}

static int text_is(const uint8_t *p, const char *text)     /* with its end mark */
{
    size_t i = 0;
    do {
        if (p[i] != (uint8_t)text[i]) return 0;
    } while (text[i++]);
    return 1;
}

int baldur_audio_acf_writable(uint32_t reg)
{
    return (reg >= 0x03 && reg <= 0x1f) || (reg >= 0x30 && reg <= 0x38) || (reg >= 0x3a && reg <= 0x3f) || (reg >= 0x50 && reg <= 0x6d);
}

int baldur_audio_acf_find(const BaldurAcfList *list, uint8_t reg, uint16_t *value)
{
    for (uint32_t i = 0; i < list->count; ++i) {
        if (list->reg[i] != reg) continue;
        *value = list->value[i];
        return 1;
    }
    return 0;
}

int baldur_audio_acf_music(const uint8_t *file, size_t bytes, unsigned channel, BaldurAcfList *list)
{
    list->count = 0;
    if (bytes < ACF_HEADER || bytes > 0x100000 || le32(file) != ACF_ID || le32(file + 0x40) != 1) return BaldurAcfHeader;
    const uint32_t table = le32(file + 0x34), entries = le32(file + 0x38), at = le32(file + 0x3c);
    if (!entries || entries > 64 || table != entries * ACF_ENTRY || at < ACF_HEADER || at > bytes || table > bytes - at) return BaldurAcfHeader;

    const uint8_t *entry = 0;
    for (uint32_t i = 0; i < entries; ++i) {
        const uint8_t *e = file + at + i * ACF_ENTRY;
        if (le16(e + 20) != channel || le16(e + 26) != ACF_MUSIC || le32(e + 28) != ACF_REGISTERS) continue;
        if (entry || !text_is(e + 4, "aw88461")) return BaldurAcfProfile;
        entry = e;
    }
    if (!entry) return BaldurAcfProfile;
    const uint32_t size = le32(entry + 32), offset = le32(entry + 36);
    if (size < ACF_BLOCK || offset > bytes || size > bytes - offset) return BaldurAcfBin;
    const uint8_t *block = file + offset;
    if (crc8(block, size) != le32(entry + 40)) return BaldurAcfCrc;

    uint32_t sum = 0;
    for (uint32_t i = 4; i < size; ++i) sum += block[i];
    if (sum != le32(block)) return BaldurAcfChecksum;
    if (!text_is(block + 24, "AW88461")) return BaldurAcfChip;
    const uint32_t count = le32(block + 60);
    if (le32(block + 4) != 0x01000000 || le32(block + 8) != 0 || le32(block + 32) != 2 || le32(block + 36) != 2 || count < 2 ||
        count > BALDUR_ACF_MAX || le32(block + 16) != 4 + 4 * count || size != ACF_BLOCK + 4 * count)
        return BaldurAcfBin;

    uint32_t n = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t reg = le16(block + ACF_BLOCK + 4 * i);
        uint16_t seen;
        if (reg == ACF_END && i == count - 1) break;
        if (!baldur_audio_acf_writable(reg)) return BaldurAcfRegister;
        list->count = n;
        if (baldur_audio_acf_find(list, (uint8_t)reg, &seen)) {list->count = 0; return BaldurAcfRegister;}
        list->reg[n] = (uint8_t)reg;
        list->value[n++] = le16(block + ACF_BLOCK + 4 * i + 2);
    }
    list->count = n;
    /* What the driver has to know to keep the amplifier muted, quiet and off the feedback line. */
    static const uint8_t needed[] = {0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x1f, 0x5e, 0x61};
    for (uint32_t i = 0; i < sizeof needed; ++i) {
        uint16_t value;
        if (!baldur_audio_acf_find(list, needed[i], &value)) {list->count = 0; return BaldurAcfRegister;}
    }
    return BaldurAcfOk;
}

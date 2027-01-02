// SPDX-License-Identifier: Apache-2.0
// TB323FU (baldur) Novatek NT36536 cascade host download and coordinate protocol. From UniXNU-iceland (same SoC and chip); the firmware
// header is parsed as Novatek's Linux driver does (tb323fu-linux drivers/input/touchscreen/nt36536), so Lenovo's file fits too.
#include "BaldurNvtProtocol.h"
#include <string.h>

#define EVENT_HOST_CMD          0x50u
#define EVENT_RESET_COMPLETE    0x60u
#define EVENT_FWINFO            0x78u
#define RESET_STATE_INIT        0xa0u
#define RESET_STATE_REK         0xa1u
#define RESET_STATE_MAX         0xafu
#define HOST_CMD_ENABLE_FW_CRC  0xaeu
#define TX_AUTO_COPY_MODE2_EN   0x56u

// NT36536 cascade memory map verified directly from OPD2513 stock NT36536 module & boot logs:
// chip_ver_trim=0x1FB104, swrst_sif=0x1FB43E, bld_spe_pups=0x1FB535, auto_copy=2 (0x56), hw_crc=2.
static const struct nvt_map map_nt36536_cascade = {
    .name            = "NT36536-cascade",
    .event_buf       = 0x130900u,
    .boot_rdy        = 0x1FB50Du,
    .tx_auto_copy_en = 0x1FC825u,
    .spi_dma_tx_info = 0x1FC814u,
    .ilm_des         = 0x1FCC30u,
    .ilm_length      = 0x1FCC34u,
    .dlm_des         = 0x1FCC40u,
    .dlm_length      = 0x1FCC44u,
    .g_ilm_checksum  = 0x1FCC38u,
    .g_dlm_checksum  = 0x1FCC48u,
    .r_ilm_checksum  = 0x1FCC7Cu,
    .r_dlm_checksum  = 0x1FCC80u,
    .bld_ilm_dlm_crc = 0x1FB532u,
    .bld_spe_pups    = 0x1FB535u,
    .enb_casc_addr   = 0x1FB12Cu,
    .enb_casc_mask   = 0x01u,
    .auto_copy_mode  = 2u,
};

static const struct nvt_map map_nt36536_alt = {
    .name            = "NT36536-cascade-11c400",
    .event_buf       = 0x11C400u,
    .boot_rdy        = 0x1FB50Du,
    .tx_auto_copy_en = 0x1FC825u,
    .spi_dma_tx_info = 0x1FC814u,
    .ilm_des         = 0x1FCC30u,
    .ilm_length      = 0x1FCC34u,
    .dlm_des         = 0x1FCC40u,
    .dlm_length      = 0x1FCC44u,
    .g_ilm_checksum  = 0x1FCC38u,
    .g_dlm_checksum  = 0x1FCC48u,
    .r_ilm_checksum  = 0x1FCC7Cu,
    .r_dlm_checksum  = 0x1FCC80u,
    .bld_ilm_dlm_crc = 0x1FB532u,
    .bld_spe_pups    = 0x1FB535u,
    .enb_casc_addr   = 0x1FB12Cu,
    .enb_casc_mask   = 0x01u,
    .auto_copy_mode  = 2u,
};

static int bus_write(struct nvt_chip *c, size_t len) {
    if (len > NVT_TRANSFER_LEN + 1u) return NVT_ERR_PARAM;
    c->scratch[0] |= 0x80u;
    return c->bus->xfer(c->bus->ctx, c->scratch, NULL, len) ? NVT_ERR_BUS : 0;
}

static void delay_ms(struct nvt_chip *c, unsigned ms) {
    if (c->bus && c->bus->delay_ms) c->bus->delay_ms(c->bus->ctx, ms);
}

int nvt_set_page(struct nvt_chip *c, uint32_t addr) {
    c->scratch[0] = 0xffu;
    c->scratch[1] = (uint8_t)((addr >> 15) & 0xffu);
    c->scratch[2] = (uint8_t)((addr >> 7) & 0xffu);
    return bus_write(c, 3u);
}

int nvt_write(struct nvt_chip *c, uint32_t addr, const uint8_t *data, size_t len) {
    if (!len || len > NVT_TRANSFER_LEN) return NVT_ERR_PARAM;
    int r = nvt_set_page(c, addr);
    if (r) return r;
    c->scratch[0] = (uint8_t)(addr & 0x7fu);
    memcpy(c->scratch + 1, data, len);
    return bus_write(c, len + 1u);
}

int nvt_write_byte(struct nvt_chip *c, uint32_t addr, uint8_t value) {
    return nvt_write(c, addr, &value, 1u);
}

static int read_at(struct nvt_chip *c, uint32_t offset7, uint8_t *out, size_t len) {
    if (!len || len > NVT_READ_MAX) return NVT_ERR_PARAM;
    memset(c->scratch, 0, len + 2u);
    c->scratch[0] = (uint8_t)(offset7 & 0x7fu);
    if (c->bus->xfer(c->bus->ctx, c->scratch, c->rxbuf, len + 2u)) return NVT_ERR_BUS;
    memcpy(out, c->rxbuf + 2, len);
    return 0;
}

int nvt_read(struct nvt_chip *c, uint32_t addr, uint8_t *out, size_t len) {
    int r = nvt_set_page(c, addr);
    if (r) return r;
    return read_at(c, addr & 0x7fu, out, len);
}

uint32_t nvt_crc32_words(const uint8_t *data, size_t len, size_t avail) {
    uint32_t checksum = 0xffffffffu;
    size_t words = (len + 4u) / 4u;
    for (size_t i = 0; i < words; ++i) {
        uint32_t w = 0;
        for (unsigned b = 0; b < 4u; ++b) {
            size_t at = i * 4u + b;
            if (at < avail) w |= (uint32_t)data[at] << (8u * b);
        }
        checksum ^= w;
        for (unsigned j = 0; j < 32u; ++j)
            checksum = (checksum & 0x80000000u) ? (checksum << 1) ^ 0x04c11db7u : (checksum << 1);
    }
    return checksum;
}

static int word_at(const uint8_t *d, size_t size, size_t pos, uint32_t *out) {
    if (pos > size || size - pos < 4u) return NVT_ERR_FW;
    *out = (uint32_t)d[pos] | ((uint32_t)d[pos + 1] << 8) |
           ((uint32_t)d[pos + 2] << 16) | ((uint32_t)d[pos + 3] << 24);
    return 0;
}

static int add_part(struct nvt_fw *fw, const char *name, uint32_t sram, uint32_t size, uint32_t bin, uint32_t crc) {
    if (!size) return 0;
    if (fw->count >= NVT_MAX_PARTITIONS || (uint64_t)bin + size > fw->size || (uint64_t)sram + size > 0x7fffffu) return NVT_ERR_FW;
    struct nvt_fw_partition *p = &fw->part[fw->count++];
    memcpy(p->name, name, 5);
    p->sram_addr = sram;
    p->size = size;
    p->bin_addr = bin;
    p->crc = crc;
    return 0;
}

static int add_part_at(struct nvt_fw *fw, const char *name, size_t pos) {
    uint32_t sram = 0, size = 0, bin = 0, crc = 0;
    if (word_at(fw->data, fw->size, pos, &sram) || word_at(fw->data, fw->size, pos + 4u, &size) ||
        word_at(fw->data, fw->size, pos + 8u, &bin) || word_at(fw->data, fw->size, pos + 12u, &crc)) return NVT_ERR_FW;
    return add_part(fw, name, sram, size, bin, crc);
}

// Header: ILM and DLM (bin, sram, size: 12 bytes each), then 16-byte entries (sram, size, bin, crc) from 0x30 up to the one that
// loads the header itself (bin 0); with 0x20 bit 1 the second controller's copy of that entry ends the next header; with 0x28 bit 4
// the DLM starts with overlay entries.
int nvt_fw_parse_nt36536(struct nvt_fw *fw, const uint8_t *d, size_t size) {
    memset(fw, 0, sizeof(*fw));
    fw->data = d;
    fw->size = size;
    uint32_t end = 0, pos = 0x30u;
    if (size < 0x250u || word_at(d, size, 0, &end) || end < 0x40u || end > size || (end & 15u)) return NVT_ERR_FW;
    fw->cascade_2nd_header = (d[0x20] & 0x02u) >> 1;
    for (unsigned list = 0; list < 2u; ++list) {
        uint32_t bin = 0, sram = 0, sz = 0;
        if (word_at(d, size, list * 12u, &bin) || word_at(d, size, 4u + list * 12u, &sram) ||
            word_at(d, size, 8u + list * 12u, &sz) || !sz || (uint64_t)bin + sz > size) return NVT_ERR_FW;
        if (add_part(fw, list ? "DLM\0" : "ILM\0", sram, sz, bin, nvt_crc32_words(d + bin, sz, size - bin))) return NVT_ERR_FW;
    }
    int header = 0;
    for (; pos + 16u <= end && !header; pos += 16u) {
        uint32_t sz = 0, bin = 0;
        if (word_at(d, size, pos + 4u, &sz) || word_at(d, size, pos + 8u, &bin)) return NVT_ERR_FW;
        header = sz && !bin;
        if (add_part_at(fw, header ? "Hdr1" : "Info", pos)) return NVT_ERR_FW;
    }
    if (!header) return NVT_ERR_FW;
    if (fw->cascade_2nd_header && add_part_at(fw, "Hdr2", 2u * pos - 16u)) return NVT_ERR_FW;
    for (unsigned i = 0; (d[0x28] & 0x10u) && i < (d[0x28] & 0x0fu); ++i)
        if (add_part_at(fw, "Ovly", fw->part[1].bin_addr + 16u * i)) return NVT_ERR_FW;
    return 0;
}

static int write_3(struct nvt_chip *c, uint32_t addr, uint32_t v) {
    uint8_t b[3] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16)};
    return nvt_write(c, addr, b, 3u);
}

static int write_4(struct nvt_chip *c, uint32_t addr, uint32_t v) {
    uint8_t b[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
    return nvt_write(c, addr, b, 4u);
}

static int write_sram_chunked(struct nvt_chip *c, const uint8_t *fw, uint32_t sram, uint32_t size, uint32_t bin,
                              uint32_t kChunk) {
    // 64-byte chunks never cross a 128-byte Novatek page; larger ones rely on the chip advancing the address (as the Linux driver does).
    while (size) {
        uint32_t page_rem = 128u - (sram & 0x7fu);
        uint32_t len = size;
        if (len > kChunk) len = kChunk;
        if (kChunk <= 128u && len > page_rem) len = page_rem;
        int r = nvt_write(c, sram, fw + bin, len);
        if (r) return r;
        sram += len;
        bin += len;
        size -= len;
    }
    return 0;
}

static int bootloader_reset(struct nvt_chip *c) {
    int r = nvt_write_byte(c, c->swrst_sif, 0x69u);
    delay_ms(c, 5u);
    return r;
}

// eng_reset: the 0x7fff80 engineering reset first. The same panel on the Y700 gen 4 works without it, so it is only a second try.
int nvt_identify_nt36536(struct nvt_chip *c, int eng_reset) {
    c->chip_ver_trim = 0x1FB104u;
    c->swrst_sif     = 0x1FB43Eu;
    c->bld_spe_pups  = 0x1FB535u;
    int r = eng_reset ? nvt_write_byte(c, 0x7FFF80u, 0x5Au) : 0;
    if (r) return r;
    if (eng_reset) delay_ms(c, 12u);

    uint8_t id[6] = {0};
    int matched = 0;
    for (unsigned retry = 0; retry < 5u && !matched; ++retry) {
        if ((r = bootloader_reset(c))) return r;
        if ((r = nvt_set_page(c, c->chip_ver_trim))) return r;
        memset(c->scratch, 0, 7u);
        c->scratch[0] = (uint8_t)(c->chip_ver_trim & 0x7fu);
        if ((r = bus_write(c, 7u))) return r;
        if ((r = read_at(c, c->chip_ver_trim & 0x7fu, id, 6u))) return r;
        memcpy(c->id, id, 6u);
        // OPD2513 NT36536: 0x15 0x0E 0x00 0x23 0x65 0x03; also accept NT36532 (0x32 0x65 0x03).
        matched = ((id[3] == 0x23u || id[3] == 0x32u) && id[4] == 0x65u && id[5] == 0x03u);
        if (!matched) delay_ms(c, 10u);
    }
    if (!matched) return NVT_ERR_CHIP;
    uint8_t casc = 0;
    if ((r = nvt_read(c, map_nt36536_cascade.enb_casc_addr, &casc, 1u))) return r;
    c->cascade = (casc & map_nt36536_cascade.enb_casc_mask) == 0;
    c->map = &map_nt36536_cascade;
    c->event_buf_addr = c->map->event_buf;
    return 0;
}

static int check_reset_state_at(struct nvt_chip *c, uint32_t event_buf, unsigned retries) {
    for (unsigned i = 0; i <= retries; ++i) {
        uint8_t b[6] = {0};
        int r = nvt_read(c, event_buf + EVENT_RESET_COMPLETE, b, 5u);
        if (r) return r;
        memcpy(c->dl_reset_state, b, 5u);
        c->dl_polls = i + 1u;
        if (b[0] >= RESET_STATE_INIT && b[0] <= RESET_STATE_MAX) return 0;
        delay_ms(c, 10u);
    }
    return NVT_ERR_TIMEOUT;
}

// Bytes per SRAM write: 64 (one Novatek page at most) unless asked for more, the other way on the second attempt, 64 on the third.
static uint32_t chunk_of(const struct nvt_chip *c, unsigned attempt) {
    const uint32_t first = c->dl_chunk_first > 64u && c->dl_chunk_first <= NVT_TRANSFER_LEN ? c->dl_chunk_first : 64u;
    if (attempt == 1u) return first;
    if (attempt == 2u) return first == 64u ? 4096u : 64u;
    return 64u;
}

int nvt_download_firmware_nt36536(struct nvt_chip *c, const struct nvt_fw *fw) {
    if (!c->map || fw->count < 2u) return NVT_ERR_PARAM;
    const struct nvt_map *m = c->map;
    for (unsigned attempt = 1u; attempt <= 3u; ++attempt) {
        c->dl_attempt = attempt;
        c->dl_stage = 1u;
        int r = bootloader_reset(c);
        if (r) { c->dl_rc = r; continue; }

        c->dl_stage = 2u;
        if ((r = write_3(c, m->ilm_des, fw->part[0].sram_addr)) ||
            (r = write_3(c, m->ilm_length, fw->part[0].size)) ||
            (r = write_4(c, m->g_ilm_checksum, fw->part[0].crc)) ||
            (r = write_3(c, m->dlm_des, fw->part[1].sram_addr)) ||
            (r = write_3(c, m->dlm_length, fw->part[1].size)) ||
            (r = write_4(c, m->g_dlm_checksum, fw->part[1].crc))) {
            c->dl_rc = r; continue;
        }

        c->dl_stage = 3u;
        if (c->cascade) {
            uint8_t ac = (m->auto_copy_mode == 2u) ? TX_AUTO_COPY_MODE2_EN : 0x01u;
            if ((r = nvt_write_byte(c, m->tx_auto_copy_en, ac))) { c->dl_rc = r; continue; }
        }

        c->dl_stage = 4u;
        c->dl_chunk = chunk_of(c, attempt);
        for (unsigned i = 0; i < fw->count; ++i) {
            const struct nvt_fw_partition *p = &fw->part[i];
            if (!p->size) continue;
            uint32_t sz = p->size + 1u;
            if ((uint64_t)p->bin_addr + sz > fw->size) sz = p->size;
            r = write_sram_chunked(c, fw->data, p->sram_addr, sz, p->bin_addr, c->dl_chunk);
            if (r) break;
        }
        if (r) { c->dl_rc = r; continue; }

        c->dl_stage = 5u;
        if (c->cascade) {
            int ok = 0;
            for (unsigned i = 0; i < 200u; ++i) {
                uint8_t v = 0xffu;
                r = nvt_read(c, m->tx_auto_copy_en, &v, 1u);
                if (r) break;
                c->dl_wait_value = v;
                c->dl_polls = i + 1u;
                if (v == 0u) { ok = 1; break; }
                delay_ms(c, 1u);
            }
            if (r || !ok) { c->dl_rc = r ? r : NVT_ERR_TIMEOUT; continue; }
        }

        c->dl_stage = 6u;
        {
            uint8_t clear[7] = {0};
            (void)nvt_write(c, m->event_buf + EVENT_RESET_COMPLETE, clear, sizeof(clear));
            // And the beginning of the report: what the firmware before left there ("I hang", 0xfd) must not be taken for this one's word.
            (void)nvt_write(c, m->event_buf, clear, sizeof(clear));
            (void)nvt_write_byte(c, m->event_buf + EVENT_HOST_CMD, HOST_CMD_ENABLE_FW_CRC);
        }

        c->dl_stage = 7u;
        if ((r = nvt_write_byte(c, m->boot_rdy, 0x01u))) { c->dl_rc = r; continue; }
        delay_ms(c, 15u);

        // Read HW CRC diagnostics regardless of outcome
        {
            uint8_t b[4] = {0};
            if (!nvt_read(c, m->bld_ilm_dlm_crc, b, 1u)) c->crc_flags = b[0];
            if (!nvt_read(c, m->g_ilm_checksum, b, 4u)) c->crc_golden[0] = (uint32_t)b[0] | ((uint32_t)b[1]<<8) | ((uint32_t)b[2]<<16) | ((uint32_t)b[3]<<24);
            if (!nvt_read(c, m->r_ilm_checksum, b, 4u)) c->crc_result[0] = (uint32_t)b[0] | ((uint32_t)b[1]<<8) | ((uint32_t)b[2]<<16) | ((uint32_t)b[3]<<24);
            if (!nvt_read(c, m->g_dlm_checksum, b, 4u)) c->crc_golden[1] = (uint32_t)b[0] | ((uint32_t)b[1]<<8) | ((uint32_t)b[2]<<16) | ((uint32_t)b[3]<<24);
            if (!nvt_read(c, m->r_dlm_checksum, b, 4u)) c->crc_result[1] = (uint32_t)b[0] | ((uint32_t)b[1]<<8) | ((uint32_t)b[2]<<16) | ((uint32_t)b[3]<<24);
        }

        c->dl_stage = 8u;
        if (check_reset_state_at(c, map_nt36536_cascade.event_buf, 15u) == 0) {
            c->map = &map_nt36536_cascade;
            c->event_buf_addr = map_nt36536_cascade.event_buf;
            // This panel's firmware reports only after its reference scan (0xa1); Linux waits for it as well.
            for (unsigned i = 0; i < 50u && c->dl_reset_state[0] < RESET_STATE_REK; ++i) {
                delay_ms(c, 10u);
                if (nvt_read(c, c->event_buf_addr + EVENT_RESET_COMPLETE, c->dl_reset_state, 5u)) break;
            }
            c->dl_rc = 0;
            return 0;
        }
        // Preserve primary 0x11C400 reset_state byte in dl_reset_state[0] before probing alt map
        uint8_t primary_rst = c->dl_reset_state[0];
        if (check_reset_state_at(c, map_nt36536_alt.event_buf, 5u) == 0) {
            c->map = &map_nt36536_alt;
            c->event_buf_addr = map_nt36536_alt.event_buf;
            c->dl_rc = 0;
            return 0;
        }
        c->dl_reset_state[0] = primary_rst;
        c->dl_rc = NVT_ERR_TIMEOUT;
    }
    return c->dl_rc ? c->dl_rc : NVT_ERR_TIMEOUT;
}

int nvt_get_fw_info_nt36536(struct nvt_chip *c, struct nvt_fw_info *info) {
    memset(info, 0, sizeof(*info));
    uint8_t b[38] = {0};
    for (unsigned retry = 0; retry < 10u; ++retry) {
        int r = nvt_read(c, c->event_buf_addr + EVENT_FWINFO, b, sizeof(b));
        if (r) return r;
        if ((uint8_t)(b[0] + b[1]) == 0xffu) {
            info->fw_ver           = b[0];
            info->x_num            = b[2];
            info->y_num            = b[3];
            info->abs_x_max        = (uint16_t)(((uint16_t)b[4] << 8) | b[5]);
            info->abs_y_max        = (uint16_t)(((uint16_t)b[6] << 8) | b[7]);
            info->pid              = (uint16_t)(((uint16_t)b[35] << 8) | b[34]);
            info->fw_type          = b[13];
            info->fw_eventbuf_prot = b[12];
            return 0;
        }
        delay_ms(c, 10u);
    }
    return NVT_ERR_TIMEOUT;
}

int nvt_read_coords_nt36536(struct nvt_chip *c, struct nvt_finger out[NVT_MAX_FINGERS],
                            unsigned *out_count, uint8_t raw[NVT_COORD_BUF_LEN]) {
    return nvt_read_frame_nt36536(c, out, out_count, raw, NVT_COORD_BUF_LEN);
}

int nvt_read_frame_nt36536(struct nvt_chip *c, struct nvt_finger out[NVT_MAX_FINGERS],
                           unsigned *out_count, uint8_t *raw, size_t length) {
    *out_count = 0;
    if (length < NVT_COORD_BUF_LEN || length > NVT_FRAME_LEN) return NVT_ERR_PARAM;
    int r = nvt_read(c, c->event_buf_addr, raw, length);
    if (r) return r;
    // NT36536 high-resolution coordinate packet (6 bytes per finger, 10 fingers at raw[0..59]),
    // from UniXNU-iceland; the same as tb323fu-linux:
    // byte 0: [7:3]=id (1..10), [2:0]=status (1=down, 2=move, 3=up, 5=palm, 6=hover)
    // byte 1..2: 16-bit big-endian X (0..19039, portrait short edge)
    // byte 3..4: 16-bit big-endian Y (0..30399, portrait long edge)
    // byte 5: touch area / pressure
    unsigned n = 0;
    for (unsigned i = 0; i < NVT_MAX_FINGERS; ++i) {
        const uint8_t *p = raw + i * 6u;
        uint8_t id = p[0] >> 3;
        uint8_t st = p[0] & 0x07u;
        if (id == 0u || id > NVT_MAX_FINGERS) continue;
        if (st == 1u || st == 2u) {
            struct nvt_finger *f = &out[n++];
            f->id       = id;
            f->active   = 1u;
            f->x        = (uint16_t)(((uint16_t)p[1] << 8) | p[2]);
            f->y        = (uint16_t)(((uint16_t)p[3] << 8) | p[4]);
            f->area     = p[5];
            f->pressure = p[5];
        }
    }
    *out_count = n;
    return 0;
}

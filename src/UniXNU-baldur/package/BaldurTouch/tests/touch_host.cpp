// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test: the firmware download against a model of the controller's memory, contacts to reports. usage: touch_host FIRMWARE
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
extern "C" {
#include "../BaldurNvtProtocol.h"
}
#include "../TouchHid.h"
#include "../TouchGesture.h"
#include "../TouchNative.h"

static std::vector<uint8_t> mem(1u << 23);
static uint32_t page;
static unsigned long engReset, transfers;
static const uint32_t kEvent = 0x130900, kAuto = 0x1FC825, kReady = 0x1FB50D, kTrim = 0x1FB104;

static int xfer(void *, const uint8_t *tx, uint8_t *rx, size_t len)
{
    ++transfers;
    if (tx[0] == 0xff && len == 3) { page = (uint32_t(tx[1]) << 15) | (uint32_t(tx[2]) << 7); return 0; }
    const uint32_t at = page | (tx[0] & 0x7f);
    if (tx[0] & 0x80) {
        assert(at + len - 1 <= mem.size());
        memcpy(&mem[at], tx + 1, len - 1);
        if (at == 0x7FFF80) ++engReset;
        if (at == kTrim) { const uint8_t id[6] = {0x15, 0x0e, 0, 0x23, 0x65, 3}; memcpy(&mem[kTrim], id, 6); }
        if (at == kReady) {   // the firmware starts
            mem[kEvent + 0x60] = 0xa1;
            uint8_t *info = &mem[kEvent + 0x78];
            info[0] = 0x12; info[1] = 0xed; info[2] = 30; info[3] = 48; info[4] = 19040 >> 8; info[5] = 19040 & 255;
            info[6] = 30400 >> 8; info[7] = 30400 & 255; info[34] = 0x9f; info[35] = 0x60;
        }
    } else {
        memcpy(rx + 2, &mem[at], len - 2);
        if (at == kAuto) mem[kAuto] = 0;   // the second controller's copy is done
    }
    return 0;
}
static void delay(void *, unsigned) {}

int main(int argc, char **argv)
{
    assert(argc == 2);
    FILE *f = fopen(argv[1], "rb");
    assert(f);
    std::vector<uint8_t> file(1u << 20);
    file.resize(fread(file.data(), 1, file.size(), f));
    fclose(f);
    nvt_fw fw;
    int rc = nvt_fw_parse_nt36536(&fw, file.data(), file.size());
    printf("firmware %zu bytes, parse %d, second header %d\n", file.size(), rc, fw.cascade_2nd_header);
    for (unsigned i = 0; i < fw.count; ++i)
        printf("  %-4s bin %#08x sram %#08x size %#07x crc %08x\n", fw.part[i].name, fw.part[i].bin_addr, fw.part[i].sram_addr,
               fw.part[i].size, fw.part[i].crc);
    assert(!rc);
    for (unsigned i = 0; i < 2; ++i) {   // the file carries the hardware CRC of its first two parts too
        uint32_t stored;
        memcpy(&stored, &file[0x18 + 4 * i], 4);
        printf("  %s stored crc %08x %s\n", fw.part[i].name, stored, stored == fw.part[i].crc ? "equal" : "DIFFERENT");
    }

    nvt_bus bus = {nullptr, xfer, delay};
    nvt_chip chip = {};
    chip.bus = &bus;
    chip.scratch = static_cast<uint8_t *>(malloc(NVT_TRANSFER_LEN + 16));
    chip.rxbuf = static_cast<uint8_t *>(malloc(NVT_READ_MAX + 16));
    assert(!nvt_identify_nt36536(&chip, 0) && !engReset && chip.cascade);
    assert(!nvt_download_firmware_nt36536(&chip, &fw) && chip.dl_attempt == 1);
    for (unsigned i = 0; i < fw.count; ++i)
        assert(!memcmp(&mem[fw.part[i].sram_addr], &file[fw.part[i].bin_addr], fw.part[i].size));
    nvt_fw_info info;
    assert(!nvt_get_fw_info_nt36536(&chip, &info) && info.abs_x_max == 19040 && info.abs_y_max == 30400 && info.pid == 0x609f);
    printf("download: %lu transfers, every part in place\n", transfers);

    // One finger at 9520, 15200 (the middle), then lifted.
    const uint8_t finger[6] = {(1 << 3) | 1, 9520 >> 8, 9520 & 255, 15200 >> 8, 15200 & 255, 20};
    memcpy(&mem[kEvent], finger, 6);
    nvt_finger out[NVT_MAX_FINGERS];
    unsigned n = 0;
    uint8_t raw[NVT_COORD_BUF_LEN];
    assert(!nvt_read_coords_nt36536(&chip, out, &n, raw) && n == 1 && out[0].x == 9520 && out[0].y == 15200);

    using namespace pianotouch;
    NativeRouter router;
    NativeOut screen;
    nativeReset(router, true);
    NativeContact c = {1, false, 951, 1519, 951, 1519};
    nativeUpdate(router, &c, 1, 1904, 3040, 1904, 3040, screen);
    assert(screen.count == 1 && screen.report[0][1] == 7 && screen.report[0][2] == 1);
    const int x = screen.report[0][3] | screen.report[0][4] << 8, y = screen.report[0][5] | screen.report[0][6] << 8;
    assert(x > 16200 && x < 16500 && y > 16200 && y < 16500);
    nativeUpdate(router, nullptr, 0, 1904, 3040, 1904, 3040, screen);
    assert(screen.count == 1 && !(screen.report[0][1] & 3));

    Gesture g;
    GestureConfig cfg;
    gestureReset(g, cfg);
    GestureOut o;
    GestureContact t = {1, false, 951, 1519, 1};
    unsigned presses = 0;
    for (unsigned i = 0; i < 10; ++i) { t.frames = i + 1; gestureUpdate(g, &t, 1, 1000 + 8 * i, o); }
    gestureUpdate(g, nullptr, 0, 1090, o);
    for (unsigned i = 0; i < o.n; ++i) presses += o.r[i].buttons == kButtonLeft;
    assert(presses == 1);
    printf("contacts: direct touch at %d,%d and lift; a tap is one click. PASS\n", x, y);
}

/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Origin: UniXNU-xiaomipad8pro commit 3365412ecd7b by way of onepluspad-2pro-macos v0.14.1, drivers/soc/bluetooth/BtFirmware.{h,c} (UPSTREAM);
 * reworked for this tablet's partitions; whole files; the folder.
 * The controller's firmware, read in place from the tablet's own partitions, never from this repository: `bluetooth_b` (the slot Android runs),
 * else `bluetooth_a`, FAT12, the files under image/ (brhbtfw20.*, brhbtnv20.*, brhperi*20.*), and `modem_b` or `modem_a`, FAT16, for the one
 * file that lives there (tmel_peach_20.elf). A file that is not found there is looked for in a folder on macOS's data volume. Read only. The
 * firmware is proprietary: nothing of it is logged but names and sizes. */
#ifndef BALDUR_BT_FIRMWARE_H
#define BALDUR_BT_FIRMWARE_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define BALDUR_BT_FIRMWARE_FOLDER "/private/var/ngpu/firmware/bt"

enum {
    BtFwOk = 0,
    BtFwNotReady = -1,    /* the UFS driver has not published the partition yet */
    BtFwNotFat = -3,
    BtFwNotFound = -4,
    BtFwReadError = -5,
    BtFwNoMemory = -6,
    BtFwTooLarge = -7,
};

static inline const char *baldur_bluetooth_fw_error(int rc)
{
    switch (rc) {
    case BtFwOk: return "ok";
    case BtFwNotReady: return "the UFS driver has no such partition (yet)";
    case BtFwNotFat: return "no usable FAT volume on it";
    case BtFwNotFound: return "file not found";
    case BtFwReadError: return "a read failed";
    case BtFwNoMemory: return "no memory";
    case BtFwTooLarge: return "empty or larger than expected";
    default: return "?";
    }
}

/* Mounts the Bluetooth firmware partition (again: nothing happens). `partition` gets the name that worked (a static string). */
int baldur_bluetooth_fw_open(const char **partition);
/* The whole file, at most `max` bytes of it, in memory of its own (give it back with baldur_bluetooth_fw_free). `from`: where it was. */
int baldur_bluetooth_fw_load(const char *name, uint32_t max, uint8_t **data, uint32_t *bytes, const char **from);
void baldur_bluetooth_fw_free(uint8_t *data, uint32_t bytes);
/* Gives the mounts back. */
void baldur_bluetooth_fw_close(void);

#ifdef __cplusplus
}
#endif
#endif

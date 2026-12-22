/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The audio DSP's firmware (image/adsp.bNN, image/adsp_dtb.bNN), read in place from the tablet's own modem partition: Lenovo's signed files
 * stay where they are, nothing is copied and no file system has to be mounted. */
#ifndef BALDUR_AUDIO_FIRMWARE_H
#define BALDUR_AUDIO_FIRMWARE_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct BaldurAudioFw BaldurAudioFw;             /* a mounted modem partition */
typedef struct BaldurAudioImage BaldurAudioImage;       /* one split image in it */

enum {
    BaldurFwOk = 0,
    BaldurFwNoPartition = -1,   /* storage not ready, or no modem partition */
    BaldurFwNotFat = -2,
    BaldurFwMemory = -3,
    BaldurFwNoFile = -4,
    BaldurFwRead = -5,
    BaldurFwDamaged = -6,       /* headers that do not describe a split image, or a piece shorter than its header says */
};

/* The slot the boot loader marks active in the partition table: 1 = a, 2 = b, 0 = cannot tell. */
unsigned baldur_audio_fw_active_slot(void);
/* slot: 1 = modem_a, 2 = modem_b, 0 = the active one, then the other. used: which one it became. */
int baldur_audio_fw_open(unsigned slot, BaldurAudioFw **fw, unsigned *used);
void baldur_audio_fw_close(BaldurAudioFw *fw);
/* name: "adsp" or "adsp_dtb". bytes: the size of the joined image that baldur_audio_fw_read reads from. */
int baldur_audio_fw_image(BaldurAudioFw *fw, const char *name, BaldurAudioImage **image, uint64_t *bytes);
void baldur_audio_fw_image_close(BaldurAudioImage *image);
/* A QcomMdtRead: context is the image, 0 on success. */
int baldur_audio_fw_read(void *image, uint64_t offset, void *to, size_t length);

#ifdef __cplusplus
}
#endif
#endif

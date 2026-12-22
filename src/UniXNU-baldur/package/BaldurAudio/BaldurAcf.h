/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The amplifiers' parameter file (/vendor/firmware/aw882xx_acf.bin of the tablet, "a15f908" format): picks one channel's Music profile
 * and checks it so strictly that anything unexpected means "no parameters". Pure code: the same file runs in the host test. */
#ifndef BALDUR_ACF_H
#define BALDUR_ACF_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

#define BALDUR_ACF_MAX 96u

typedef struct {
    uint32_t count;                     /* registers, in the file's order */
    uint8_t reg[BALDUR_ACF_MAX];
    uint16_t value[BALDUR_ACF_MAX];
} BaldurAcfList;

enum {
    BaldurAcfOk = 0,
    BaldurAcfHeader = -1,               /* not this file format */
    BaldurAcfProfile = -2,              /* no Music profile, or more than one, for this channel */
    BaldurAcfCrc = -3,
    BaldurAcfBin = -4,                  /* the profile is not a register list of a 16-bit chip */
    BaldurAcfChecksum = -5,
    BaldurAcfChip = -6,                 /* made for another chip */
    BaldurAcfRegister = -7,             /* a register nobody may write, a double one, or a needed one is missing */
};

int baldur_audio_acf_music(const uint8_t *file, size_t bytes, unsigned channel, BaldurAcfList *list);
/* The value of reg in the list; 0 when it is not there. */
int baldur_audio_acf_find(const BaldurAcfList *list, uint8_t reg, uint16_t *value);
/* The registers a profile may set: configuration only, never status, identification, test or trim registers. */
int baldur_audio_acf_writable(uint32_t reg);

#ifdef __cplusplus
}
#endif
#endif

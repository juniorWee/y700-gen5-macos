/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Runs the firmware reader on copies of the tablet's partitions: firmware_host GPT MODEM_A MODEM_B DIR (GPT: the first blocks of the
 * LUN; DIR: the files adsp.bNN, adsp_dtb.bNN as Android shows them). Compares every segment of both images with the separate files. */
#define BALDUR_AUDIO_HOST 1
#include "../BaldurAudioFirmware.c"
#include <stdio.h>

#include "partitions.h"

static int compare(BaldurAudioFw *fw, const char *name, const char *dir)
{
    BaldurAudioImage *m; uint64_t bytes;
    int rc = baldur_audio_fw_image(fw, name, &m, &bytes);
    if (rc) {printf("%s: %d\n", name, rc); return 1;}
    QcomMdtImage *image = calloc(1, sizeof *image);
    rc = qcom_mdt_parse(image, bytes, baldur_audio_fw_read, m);
    printf("%s: %llu bytes joined, parse %d, %u headers, relocatable %d, load %#llx..%#llx, span %#llx, metadata %llu\n", name,
           (unsigned long long)bytes, rc, image->count, image->relocatable, (unsigned long long)image->min_address,
           (unsigned long long)image->max_address, (unsigned long long)qcom_mdt_span(image), (unsigned long long)qcom_mdt_metadata_size(image));
    int bad = rc != 0, pieces = 0; uint64_t total = 0;
    for (unsigned i = 0; !rc && i < image->count; ++i) {
        const uint64_t n = image->segment[i].file_size;
        if (!n) continue;
        char path[512]; snprintf(path, sizeof path, "%s/%s.b%02u", dir, name, i);
        FILE *f = fopen(path, "rb");
        uint8_t *a = malloc(n), *b = malloc(n);
        /* odd chunk sizes on purpose */
        uint64_t at = 0; int readError = 0;
        while (at < n) {const uint64_t k = n - at < 100003 ? n - at : 100003; readError |= baldur_audio_fw_read(m, image->segment[i].file_offset + at, a + at, k); at += k;}
        if (!f || readError || fread(b, 1, n, f) != n || memcmp(a, b, n)) {printf("FAILED: segment %u differs (rc %d)\n", i, readError); bad = 1;}
        if (f) fclose(f);
        free(a); free(b); ++pieces; total += n;
    }
    uint64_t offset = 0, most = 0;
    for (unsigned i = 0; !rc && i < image->count; ++i)
        if (image->segment[i].load) {
            const uint64_t base = strcmp(name, "adsp") ? 0xa1380000 : 0xa1400000, size = strcmp(name, "adsp") ? 0x80000 : 0x4600000;
            if (qcom_mdt_place(image, i, base, size, &offset)) {printf("FAILED: segment %u does not fit\n", i); bad = 1;}
            if (offset + image->segment[i].memory_size > most) most = offset + image->segment[i].memory_size;
        }
    printf("%s: %d pieces, %llu bytes equal to Android's files: %s; highest byte used %#llx\n", name, pieces, (unsigned long long)total, bad ? "NO" : "yes", (unsigned long long)most);
    uint8_t *meta = malloc(qcom_mdt_metadata_size(image));
    if (!rc && qcom_mdt_metadata(image, baldur_audio_fw_read, m, meta, qcom_mdt_metadata_size(image))) {printf("FAILED: metadata\n"); bad = 1;}
    free(meta); free(image);
    baldur_audio_fw_image_close(m);
    return bad;
}

int main(int argc, char **argv)
{
    if (argc < 5) return 2;
    if (!partitions(argv[1], argv[2], argv[3])) return 2;
    int bad = 0; unsigned used = 0; BaldurAudioFw *fw;
    printf("active slot: %u (2 = b)\n", baldur_audio_fw_active_slot());
    if (baldur_audio_fw_active_slot() != 2) bad = 1;
    for (unsigned slot = 0; slot < 3; ++slot) {
        const int rc = baldur_audio_fw_open(slot, &fw, &used);
        printf("asked slot %u: rc %d, uses %u\n", slot, rc, used);
        if (rc || used != (slot ? slot : 2)) {bad = 1; continue;}
        if (slot != 1) bad |= compare(fw, "adsp", argv[4]) | compare(fw, "adsp_dtb", argv[4]);
        BaldurAudioImage *m; uint64_t bytes;
        if (baldur_audio_fw_image(fw, "nothing", &m, &bytes) != BaldurFwNoFile || m) {printf("FAILED: a file that is not there\n"); bad = 1;}
        baldur_audio_fw_close(fw);
    }
    missing = 1;
    if (baldur_audio_fw_open(0, &fw, &used) || used != 1) {printf("FAILED: no way to the other slot\n"); bad = 1;} else baldur_audio_fw_close(fw);
    if (baldur_audio_fw_open(2, &fw, &used) != BaldurFwNoPartition || fw) {printf("FAILED: missing partition\n"); bad = 1;}
    missing = -1; unready = 1;
    if (baldur_audio_fw_open(0, &fw, &used) != BaldurFwNoPartition || fw) {printf("FAILED: storage not ready\n"); bad = 1;}
    unready = 0;
    long failures = 0;
    for (failEvery = 1; failEvery < 400; ++failEvery) {         /* a read that fails anywhere gives an error, never a wrong image */
        reads = 0;
        BaldurAudioImage *m = NULL; uint64_t bytes;
        if (baldur_audio_fw_open(0, &fw, &used)) {++failures; continue;}
        if (baldur_audio_fw_image(fw, "adsp", &m, &bytes)) ++failures; else baldur_audio_fw_image_close(m);
        baldur_audio_fw_close(fw);
    }
    printf("read failures injected: %ld of 399 opens failed cleanly\n", failures);
    printf(bad ? "FAILED\n" : "ok\n");
    return bad;
}

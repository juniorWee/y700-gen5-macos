// SPDX-License-Identifier: BSD-2-Clause-Patent
// What the build script links into the kernel as constants, filled from a file here.
#include <stdint.h>
#include <stdio.h>
_Alignas(8) uint8_t baldur_sensors_pack[4 << 20];
uint32_t baldur_sensors_pack_len;
int pack_load(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    baldur_sensors_pack_len = (uint32_t)fread(baldur_sensors_pack, 1, sizeof baldur_sensors_pack, f);
    return fclose(f);
}

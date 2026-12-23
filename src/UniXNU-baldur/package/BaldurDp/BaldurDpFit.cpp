// SPDX-License-Identifier: BSD-2-Clause-Patent
// BaldurDpFit.h for the kernel: a file of its own, because it alone is compiled with vector registers (scripts/build-baldur-dp.py). The kernel saves
// them at every exception.
#include "BaldurDpFit.h"
#include "BaldurDpDisplay.h"

extern "C" uint32_t baldur_dp_fit_bytes(void) {return sizeof(FitTables);}
extern "C" bool baldur_dp_fit(void *tables, uint8_t *to, uint64_t toStride, uint32_t toW, uint32_t toH, const uint8_t *from, uint64_t fromStride, uint32_t fromW, uint32_t fromH,
                              const bool *going)
{
    return fitPicture(*static_cast<FitTables *>(tables), to, toStride, toW, toH, from, fromStride, fromW, fromH, going);
}

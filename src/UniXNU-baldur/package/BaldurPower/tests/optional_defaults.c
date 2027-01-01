// SPDX-License-Identifier: BSD-2-Clause-Patent
// Builds without BaldurPower still link the GPU driver's y700_gpu_percent() call to a 100% default.
#include <stdint.h>
#include <stdio.h>

uint32_t y700_gpu_percent(void);
void IOLog(const char *format, ...) { (void)format; }

int main(void)
{
    if (y700_gpu_percent() != 100u) return 1;
    puts("optional_defaults: all passed");
    return 0;
}

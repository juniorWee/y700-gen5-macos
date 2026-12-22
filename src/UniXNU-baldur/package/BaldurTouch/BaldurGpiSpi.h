// SPDX-License-Identifier: BSD-2-Clause-Patent
// SPI on QUPv3 wrapper 4 serial engine 0 through the GPI DMA engine (gpi_dma4, GPII 1). The engine's FIFO is switched off by firmware
// (IF_DISABLE 1), so a transfer goes through GPI rings; register sequence from UniXNU-wuji's TouchProbe.cpp (same SM8850 block,
// verified there on a device), after pandora's.
#ifndef BALDUR_GPI_SPI_H
#define BALDUR_GPI_SPI_H
#include <stddef.h>
#include <stdint.h>

// se: the mapped serial engine, its clocks on. dfsLevel selects the engine's clock source, divider divides it.
bool baldur_gpi_spi_start(volatile uint32_t *se, unsigned dfsLevel, unsigned divider);
// One full-duplex transfer with chip select held, at most 8192 bytes; rx may be null. 0, or a negative error.
int baldur_gpi_spi_transfer(const uint8_t *tx, uint8_t *rx, size_t len);
#endif

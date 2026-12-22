/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Origin: onepluspad-2pro-macos v0.14.1, drivers/soc/bluetooth/Sm8750BtTtyState.h (UPSTREAM). Renamed only.
 * When a read, write or select on /dev/cu.BLTH may go on, waits or fails; portable (BtTty.c and the host tests).
 * Stock bluetoothd bm3_uart.c treats EAGAIN on a blocking write and EIO on read as fatal errors. */
#ifndef BALDUR_BT_TTY_STATE_H
#define BALDUR_BT_TTY_STATE_H

#include <stdbool.h>
#include <stdint.h>
#ifdef KERNEL
#include <sys/errno.h>
#else
#include <errno.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

enum baldur_bt_tty_io_action { BALDUR_BT_TTY_READY, BALDUR_BT_TTY_BLOCK, BALDUR_BT_TTY_ERR };

static inline int baldur_bt_tty_io_status(bool open, bool closing, int boot)
{
	return (!open || closing) ? ENXIO : (boot < 0 ? EAGAIN : boot ? EIO : 0);
}

static inline enum baldur_bt_tty_io_action baldur_bt_tty_read_step(
	bool open, bool closing, int boot, bool nonblock, uint32_t rx_len, int *out_err)
{
	if (rx_len > 0) return (*out_err = 0), BALDUR_BT_TTY_READY;
	const int st = baldur_bt_tty_io_status(open, closing, boot);
	if (st && st != EAGAIN) return (*out_err = st), BALDUR_BT_TTY_ERR;
	if (nonblock) return (*out_err = EAGAIN), BALDUR_BT_TTY_ERR;
	return (*out_err = 0), BALDUR_BT_TTY_BLOCK;
}

static inline enum baldur_bt_tty_io_action baldur_bt_tty_write_step(
	bool open, bool closing, int boot, bool nonblock,
	uint32_t need, uint32_t tx_len, uint32_t fifo_cap, int *out_err)
{
	const int st = baldur_bt_tty_io_status(open, closing, boot);
	if (st && st != EAGAIN) return (*out_err = st), BALDUR_BT_TTY_ERR;
	if (!st && tx_len <= fifo_cap && need <= fifo_cap - tx_len) return (*out_err = 0), BALDUR_BT_TTY_READY;
	if (nonblock) return (*out_err = EAGAIN), BALDUR_BT_TTY_ERR;
	return (*out_err = 0), BALDUR_BT_TTY_BLOCK;
}

static inline bool baldur_bt_tty_select_ready(
	bool open, bool closing, int boot, bool is_write, uint32_t rx_len, uint32_t tx_len, uint32_t fifo_cap)
{
	const int st = baldur_bt_tty_io_status(open, closing, boot);
	if (st && st != EAGAIN) return true;
	return is_write ? (!st && tx_len < fifo_cap) : (rx_len > 0);
}

#ifdef __cplusplus
}
#endif
#endif

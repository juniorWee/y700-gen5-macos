// SPDX-License-Identifier: BSD-2-Clause-Patent
// One line to the log as "BALDUR Video: ...", without a newline at the end. Any thread, not from an interrupt.
#pragma once
extern "C" void baldur_video_log(const char *format, ...) __attribute__((format(printf, 1, 2)));

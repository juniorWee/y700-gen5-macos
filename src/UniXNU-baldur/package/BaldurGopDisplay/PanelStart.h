// SPDX-License-Identifier: BSD-2-Clause-Patent
// The glass's start from its reset, as Lenovo's Android does it at every wake: mdss_dsi_baldur_nt36523_csot_3k_dsc_vid in this tablet's device tree
// (qcom,mdss-dsi-reset-sequence, qcom,mdss-dsi-on-command); tb323fu-linux sends the same (patch 0020). Not all of it is about the picture: the NT36523 is glass
// and touch controller in one, and the touch half works in the gaps that the picture half leaves it. Woken up with "sleep out" alone the picture is
// there, but the touch half's firmware never finishes its first scan, or its watchdog says that it hangs (logs 22, 24, 46), whatever is done to the touch half.
#pragma once
#include <stdint.h>

namespace baldur_panel {

struct LineStep {uint8_t high, ms;};
constexpr LineStep kLineSteps[] = {{0, 11}, {1, 1}, {0, 3}, {1, 10}};
constexpr uint32_t kSetupSettle = 105, kSetupShown = 40;            // ms after sleep out and after display on, Lenovo's

struct SetupCommand {uint8_t length, bytes[17];};
constexpr SetupCommand kSetup[] = {
    {2, {0xff, 0x23}}, {2, {0xfb, 0x01}}, {2, {0x89, 0xa4}},        // 0xff: which page of registers, 0xfb 1: keep what is not written
    {2, {0xff, 0xe0}}, {2, {0xfb, 0x01}}, {2, {0xbb, 0x00}},
    {2, {0xff, 0xf0}}, {2, {0xfb, 0x01}}, {2, {0xe6, 0x02}},
    {2, {0xff, 0x27}}, {2, {0xfb, 0x01}}, {2, {0xd0, 0x33}}, {2, {0xd1, 0x05}}, {2, {0xde, 0x43}}, {2, {0xdf, 0x02}},
    {2, {0xff, 0x10}}, {2, {0xfb, 0x01}},
    {10, {0x3b, 0x03, 0x4e, 0x1a, 0x04, 0x04, 0x01, 0x80, 0x36, 0x36}},     // the gaps between pictures
    {2, {0x60, 0x00}}, {3, {0x90, 0x03, 0x00}},                             // compressed pictures, and how they are:
    {17, {0x91, 0xab, 0xa8, 0x00, 0x14, 0xd2, 0x00, 0x00, 0x00, 0x01, 0xb9, 0x00, 0x06, 0x05, 0x7a, 0x05, 0xb8}},
    {3, {0x92, 0x10, 0xe0}}, {3, {0xb2, 0x91, 0x80}}, {2, {0xb3, 0x40}},
};
constexpr uint32_t kSetupCount = sizeof kSetup / sizeof kSetup[0];

// As the links' hosts read it from memory: length, type, "long, the last one", then the bytes, filled up to whole words. Returns the bytes used.
inline uint32_t packLong(const SetupCommand &command, uint8_t *out)
{
    const uint32_t whole = (4u + command.length + 3u) & ~3u;
    out[0] = command.length, out[1] = 0, out[2] = 0x39, out[3] = 0xc0;
    for (uint32_t i = 4; i < whole; ++i) out[i] = i - 4 < command.length ? command.bytes[i - 4] : 0xff;
    return whole;
}

}  // namespace baldur_panel

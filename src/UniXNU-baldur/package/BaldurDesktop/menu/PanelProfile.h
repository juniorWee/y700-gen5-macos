// SPDX-License-Identifier: BSD-2-Clause-Patent
// A colour profile of the panel. For a built-in display Core Animation 27 does not read the primaries the driver gives (DisplayAttributes): it
// takes sRGB or P3 after the device tree's artwork-display-gamut, and with P3 also picks 10-bit compressed framebuffers this display path cannot
// show. So the tree says sRGB, and the panel's real primaries reach macOS as a display profile of the user, as from a calibration tool.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>

typedef struct { double rx, ry, gx, gy, bx, by, gamma; } PanelColours;
enum { kPanelProfileBytes = 492 };

static inline int panel_colours_plausible(const PanelColours *c) {
    const double v[6] = {c->rx, c->ry, c->gx, c->gy, c->bx, c->by};
    for (int i = 0; i < 6; ++i) if (!(v[i] > 0.02 && v[i] < 0.85)) return 0;
    const double area = fabs((c->gx - c->rx) * (c->by - c->ry) - (c->bx - c->rx) * (c->gy - c->ry)) / 2;
    return c->rx + c->ry <= 1 && c->gx + c->gy <= 1 && c->bx + c->by <= 1 && area > 0.09 && c->gamma > 1.5 && c->gamma < 3;   // sRGB: 0.112
}

static inline void panel_profile_invert(const double m[9], double r[9]) {
    const double d = m[0] * (m[4] * m[8] - m[5] * m[7]) - m[1] * (m[3] * m[8] - m[5] * m[6]) + m[2] * (m[3] * m[7] - m[4] * m[6]);
    for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) {
        const int a = (j + 1) % 3, b = (j + 2) % 3, c = (i + 1) % 3, e = (i + 2) % 3;
        r[i * 3 + j] = (m[a * 3 + c] * m[b * 3 + e] - m[a * 3 + e] * m[b * 3 + c]) / d;
    }
}
static inline void panel_profile_multiply(const double a[9], const double b[9], double r[9]) {
    for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j)
        r[i * 3 + j] = a[i * 3] * b[j] + a[i * 3 + 1] * b[3 + j] + a[i * 3 + 2] * b[6 + j];
}

// The columns are the primaries' XYZ, adapted from D65 (what the panel's white is set to) to D50, the profile space's white. chad: that adaption.
static inline void panel_profile_matrix(const PanelColours *c, double colorants[9], double chad[9]) {
    static const double bradford[9] = {0.8951, 0.2664, -0.1614, -0.7502, 1.7135, 0.0367, 0.0389, -0.0685, 1.0296};
    const double d65[3] = {0.3127 / 0.3290, 1, (1 - 0.3127 - 0.3290) / 0.3290}, d50[3] = {0.9642, 1, 0.8249};
    const double p[9] = {c->rx / c->ry, c->gx / c->gy, c->bx / c->by, 1, 1, 1, (1 - c->rx - c->ry) / c->ry, (1 - c->gx - c->gy) / c->gy, (1 - c->bx - c->by) / c->by};
    double inverse[9], scaled[9], back[9], cones[9];
    panel_profile_invert(p, inverse);
    for (int j = 0; j < 3; ++j) {
        const double s = inverse[j * 3] * d65[0] + inverse[j * 3 + 1] * d65[1] + inverse[j * 3 + 2] * d65[2];
        for (int i = 0; i < 3; ++i) scaled[i * 3 + j] = p[i * 3 + j] * s;
    }
    for (int i = 0; i < 3; ++i) {
        double from = 0, to = 0;
        for (int j = 0; j < 3; ++j) { from += bradford[i * 3 + j] * d65[j]; to += bradford[i * 3 + j] * d50[j]; }
        for (int j = 0; j < 3; ++j) cones[i * 3 + j] = bradford[i * 3 + j] * to / from;
    }
    panel_profile_invert(bradford, back);
    panel_profile_multiply(back, cones, chad);
    panel_profile_multiply(chad, scaled, colorants);
}

static inline void panel_profile_put(uint8_t *at, uint32_t v) { at[0] = v >> 24; at[1] = v >> 16; at[2] = v >> 8; at[3] = v; }
static inline void panel_profile_fixed(uint8_t *at, double v) { panel_profile_put(at, (uint32_t)(int32_t)lround(v * 65536)); }

// An ICC 4.3 display profile: three colorants and one curve. year, month, day: when it was made.
static inline void panel_profile_write(uint8_t out[kPanelProfileBytes], const PanelColours *c, int year, int month, int day) {
    static const char name[] = "Y700 Panel", rights[] = "No copyright";
    double m[9], chad[9];
    panel_profile_matrix(c, m, chad);
    memset(out, 0, kPanelProfileBytes);
    panel_profile_put(out, kPanelProfileBytes);
    panel_profile_put(out + 8, 0x04300000);
    memcpy(out + 12, "mntrRGB XYZ ", 12);
    out[24] = year >> 8; out[25] = year; out[27] = month; out[29] = day;
    memcpy(out + 36, "acspAPPL", 8);
    panel_profile_fixed(out + 68, 0.9642);
    panel_profile_fixed(out + 72, 1);
    panel_profile_fixed(out + 76, 0.8249);
    static const char tags[10][5] = {"desc", "cprt", "wtpt", "chad", "rXYZ", "gXYZ", "bXYZ", "rTRC", "gTRC", "bTRC"};
    uint32_t at = 132 + 10 * 12;
    panel_profile_put(out + 128, 10);
    for (int t = 0; t < 10; ++t) {
        uint8_t *entry = out + 132 + 12 * t, *body = out + at;
        uint32_t bytes = 20;
        if (t < 2) {
            const char *text = t ? rights : name;
            const uint32_t n = (uint32_t)strlen(text);
            memcpy(body, "mluc", 4);
            panel_profile_put(body + 8, 1);
            panel_profile_put(body + 12, 12);
            memcpy(body + 16, "enUS", 4);
            panel_profile_put(body + 20, 2 * n);
            panel_profile_put(body + 24, 28);
            for (uint32_t i = 0; i < n; ++i) body[28 + 2 * i + 1] = (uint8_t)text[i];
            bytes = 28 + 2 * n;
        } else if (t == 3) {
            memcpy(body, "sf32", 4);
            for (int i = 0; i < 9; ++i) panel_profile_fixed(body + 8 + 4 * i, chad[i]);
            bytes = 44;
        } else if (t < 7) {
            memcpy(body, "XYZ ", 4);
            const double white[3] = {0.9642, 1, 0.8249};
            for (int i = 0; i < 3; ++i) panel_profile_fixed(body + 8 + 4 * i, t == 2 ? white[i] : m[3 * i + t - 4]);
        } else if (t > 7) {
            bytes = 16;                                              // one curve for all three
        } else {
            memcpy(body, "para", 4);
            panel_profile_fixed(body + 12, c->gamma);
            bytes = 16;
        }
        memcpy(entry, tags[t], 4);
        panel_profile_put(entry + 4, t > 7 ? at - 16 : at);
        panel_profile_put(entry + 8, bytes);
        if (t <= 7) at += (bytes + 3) & ~3u;
    }
}

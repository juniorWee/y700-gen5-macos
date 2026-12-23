// SPDX-License-Identifier: MIT
// The command buffer with which the Adreno 840's 2D engine turns the picture by a quarter onto the panel's buffer: one CP_BLIT over the whole
// panel. No IOKit, no hardware: tests/gpu_turn_packets.cpp compares it word by word with what NativeMetal's writer and Mesa's register headers make.
//
// Registers and their meaning: Mesa's a6xx.xml (MIT); the order of the packets: Turnip's r2d_* functions (tu_clear_blit.cc, MIT), which use this
// engine for VK_QCOM_rotated_copy_commands on every generation. Picture and panel have the same format and byte order here (8_8_8_8, no swap), so
// that every byte arrives as it is.
#pragma once
#include <stdint.h>
#include "GpuTurnPreamble.h"

namespace baldur_gputurn {

struct Blit {
    uint64_t picture;           // GPU addresses, multiples of 64
    uint64_t panel;
    uint32_t pictureStride;     // bytes, multiples of 64
    uint32_t panelStride;
    uint32_t width, height;     // of the picture; the panel is height wide and width high
    uint32_t turn;              // 90 or 270, as in PanelTurn.h
    uint64_t times;             // where the GPU's clock is written: two 64-bit values, before and after
};

constexpr uint32_t kMost = 16384;                                       // pixels either way: what the engine's fields hold
constexpr uint32_t kWords = sizeof kPreamble / 4 + 80;                  // more than build() needs

inline bool usable(const Blit &b)
{
    return b.picture && b.panel && b.times && !((b.picture | b.panel | b.pictureStride | b.panelStride) & 63) && !(b.times & 7) && b.width > 1 && b.height > 1 &&
           b.width <= kMost && b.height <= kMost && b.pictureStride >= b.width * 4 && b.panelStride >= b.height * 4 && b.pictureStride < (1u << 20) &&
           b.panelStride < (1u << 20) && (b.turn == 90 || b.turn == 270);
}

// The ways a 2D copy can go; the numbers of enum a6xx_rotation. Clockwise by 90: picture (x, y) -> (height - 1 - y, x), which is PanelTurn's 270.
enum : uint32_t {kClockwise = 1, kCounterClockwise = 3};
inline uint32_t rotation(uint32_t turn) { return turn == 270 ? kClockwise : kCounterClockwise; }

namespace detail {
constexpr uint32_t odd(uint32_t v) { return (0x9669u >> (0xf & (v ^ v >> 4 ^ v >> 8 ^ v >> 12 ^ v >> 16 ^ v >> 20 ^ v >> 24 ^ v >> 28))) & 1; }
constexpr uint32_t type4(uint32_t reg, uint32_t count) { return 4u << 28 | count | odd(count) << 7 | (reg & 0x3ffff) << 8 | odd(reg) << 27; }
constexpr uint32_t type7(uint32_t op, uint32_t count) { return 7u << 28 | count | odd(count) << 15 | (op & 0x7f) << 16 | odd(op) << 23; }
enum : uint32_t {
    kWaitForIdle = 0x26, kWaitMemWrites = 0x12, kSetDrawState = 0x43, kSetMarker = 0x65, kEventWrite = 0x46, kBlit = 0x2c, kRegToMem = 0x3e,
    kColourClean = 0x21, kDepthClean = 0x20, kCacheClean = 0x31, kResolveClean = 0x1a,
    kFormat = 0x30,                                                     // FMT6_8_8_8_8_UNORM
    kClock = 0x08e7,                                                    // CP_ALWAYS_ON_COUNTER, 19.2 MHz
};
}  // namespace detail

// Writes the commands. out: room for kWords. Returns how many there are; 0: it cannot be done.
inline uint32_t build(const Blit &b, uint32_t *out)
{
    using namespace detail;
    if (!usable(b)) return 0;
    uint32_t n = 0;
    auto word = [&](uint32_t v) { out[n++] = v; };
    auto address = [&](uint64_t v) { word(uint32_t(v)), word(uint32_t(v >> 32)); };
    auto set = [&](uint32_t reg, uint32_t v) { word(type4(reg, 1)), word(v); };
    auto event = [&](uint32_t v) { word(type7(kEventWrite, 1)), word(v); };
    auto time = [&](uint64_t at) { word(type7(kRegToMem, 3)), word(kClock | 2u << 18 | 1u << 30), address(at); };

    for (uint32_t v : kPreamble) word(v);
    word(type7(kWaitForIdle, 0));
    time(b.times);
    word(type7(kSetDrawState, 3)), word(1u << 18), address(0);          // no draw state groups
    word(type7(kSetMarker, 1)), word(0xc);                              // RM6_BLIT2DSCALE
    const uint32_t control = rotation(b.turn) | kFormat << 8 | 0xfu << 20;     // all four channels, R2D_UNORM8, TYPE_TILED
    set(0x8c01, 0);                                                     // RB_A2D_PIXEL_CNTL
    set(0x8c00, control);                                               // RB_A2D_BLT_CNTL
    set(0x8500, control);                                               // GRAS_A2D_BLT_CNTL
    set(0xb2d2, 1u << 29);                                              // TPL1_A2D_BLT_CNTL: a 2D texture
    set(0xa9bf, kFormat << 3 | 0xfu << 12);                             // SP_A2D_OUTPUT_INFO
    word(type4(0xb2c0, 5));                                             // TPL1_A2D_SRC_TEXTURE_INFO, SIZE, BASE, PITCH
    word(kFormat | 1u << 20 | 1u << 22), word(b.width | b.height << 15), address(b.picture), word(b.pictureStride << 3);
    word(type4(0xb2ca, 3)), word(0), address(0);                        // no compression
    word(type4(0x8c17, 4));                                             // RB_A2D_DEST_BUFFER_INFO, BASE, PITCH
    word(kFormat), address(b.panel), word(b.panelStride >> 6);
    word(type4(0x8c20, 3)), word(0), address(0);
    const uint32_t last = (b.height - 1) | (b.width - 1) << 16;
    word(type4(0x8505, 2)), word(0), word(last);                        // GRAS_A2D_DEST_TL, BR
    word(type4(0x8501, 4)), word(0), word((b.width - 1) << 8), word(0), word((b.height - 1) << 8);      // GRAS_A2D_SRC_XMIN, XMAX, YMIN, YMAX
    word(type4(0x8507, 2)), word(0), word(last);                        // GRAS_A2D_SCISSOR_TL, BR
    word(type7(kBlit, 1)), word(3);                                     // BLIT_OP_SCALE
    // Everything the engine has written goes to memory; the ring's own end of a submission cleans again and writes the fence.
    event(kColourClean), event(kDepthClean), event(kCacheClean), event(kResolveClean);
    word(type7(kWaitMemWrites, 0)), word(type7(kWaitForIdle, 0));
    time(b.times + 8);
    word(type7(kWaitMemWrites, 0));
    return n;
}

}  // namespace baldur_gputurn

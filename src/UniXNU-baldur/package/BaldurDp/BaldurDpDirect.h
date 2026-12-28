// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// The monitor's pipe reading WindowServer's own picture (baldur-dp-direct=1): what is decided without hardware. BaldurDpSmmu.h writes the
// registers, BaldurDpDisplay.cpp holds the surfaces, tests/direct.cpp checks this file.
//
// Why a table: the display controller's address registers hold 32 bits, and macOS's memory begins at 0x8c0000000. So its stream in the apps
// SMMU, which the boot loader routes to a context bank with translation off, gets a table of ours: the two gigabytes of low memory one to
// one, where the panel's buffer (0xfc800000), its spare frames and the monitor's two frames (0xbe000000, 0xc0000000) are, so that nothing
// changes for them; and four windows of 64 MiB from 0x40000000 on, below any memory, each holding the pages of one surface. What a window
// does not hold reads as one black page, never a fault (mzakamin-hub/UniXNU-iceland, hakios_iceland_dpu.c: "empty is black"). Everything
// below the windows and between them and the memory faults, and a fault is reported, not stalled (the bank's control word).
//
// VMSAv8-64, 4 KiB granule, a 32-bit input (T0SZ 32: the walk begins at level 1 with four entries). Level 1: [0] nothing, [1] the windows'
// level-2 table, [2] and [3] one-gigabyte blocks. Level 2, one page: 128 entries, each a level-3 table for one 2 MiB piece of a window.
// The tables take 131 pages in a row: level 1, level 2, 128 of level 3, and the black page last.
#include <stdint.h>
#include <string.h>

namespace baldur_dp_direct {

constexpr unsigned kWindows = 4, kPage = 4096;
constexpr uint32_t kWindowBytes = 64u << 20, kWindowBase = 0x40000000u, kPagesPerWindow = kWindowBytes / kPage;
constexpr unsigned kTablesPerWindow = kWindowBytes >> 21, kTablePages = 2 + kWindows * kTablesPerWindow + 1;
constexpr uint64_t kIdentityBegin = 0x80000000ull, kIdentityEnd = 0x100000000ull;
constexpr uint32_t kMostStride = 0xffff;                            // the stride register's width

// Descriptor bits (Arm ARM D5.3): not global, access flag, inner shareable, read and write for all, attribute 0 (MAIR0: Normal, not
// cached in or out, as the controller's reads pass today). Type 1 at level 1 is a block; 3 is a table, or a page at level 3.
constexpr uint64_t kBits = 1ull << 11 | 1ull << 10 | 3ull << 8 | 1ull << 6;
// Every leaf is non-global (nG): the bank's ASIDPNE bit is not kept by this SMMU (log 166), so only the descriptors tie our translations to our ASID,
// which the TLB invalidation by ASID relies on.
static_assert(kBits & 1ull << 11, "stage-1 leaves must be non-global");
constexpr uint64_t kAddressBits = 0xfffffffff000ull;

struct Table {
    uint64_t *word;                                                 // kTablePages pages in a row, their first word
    uint64_t pa;                                                    // where the SMMU finds them

    uint64_t *page(unsigned n) const {return word + n * (kPage / 8);}
    uint64_t pageAt(unsigned n) const {return pa + uint64_t(n) * kPage;}
    uint64_t black() const {return pageAt(kTablePages - 1) | kBits | 3;}
    static unsigned level3(unsigned window, unsigned piece) {return 2 + window * kTablesPerWindow + piece;}

    void build()
    {
        memset(word, 0, uint64_t(kTablePages) * kPage);
        page(0)[1] = pageAt(1) | 3;
        page(0)[2] = kIdentityBegin | kBits | 1;
        page(0)[3] = (kIdentityBegin + (1ull << 30)) | kBits | 1;
        for (unsigned w = 0; w < kWindows; ++w)
            for (unsigned p = 0; p < kTablesPerWindow; ++p) page(1)[w * kTablesPerWindow + p] = pageAt(level3(w, p)) | 3;
        for (unsigned w = 0; w < kWindows; ++w) (void)fill(w, nullptr, 0);
    }
    // COUNT pages, 4 KiB each, into window W from its start, the rest black. false: no such window, or too many.
    bool fill(unsigned w, const uint64_t *pages, uint32_t count)
    {
        if (w >= kWindows || count > kPagesPerWindow || (count && !pages)) return false;
        uint64_t *l3 = page(level3(w, 0));                          // the window's tables are one array
        for (uint32_t i = 0; i < kPagesPerWindow; ++i) l3[i] = i < count ? (pages[i] & kAddressBits) | kBits | 3 : black();
        return true;
    }
    // What fill(w) writes, for the cache clean.
    static void filled(unsigned w, uint32_t *offset, uint32_t *bytes)
    {
        *offset = level3(w, 0) * kPage;
        *bytes = kTablesPerWindow * kPage;
    }
    // As the SMMU would walk: the physical address of IOVA, 0 for a fault. level: where the walk ended.
    uint64_t walk(uint32_t iova, unsigned *level = nullptr) const
    {
        const uint64_t l1 = page(0)[iova >> 30];
        if (level) *level = 1;
        if (!(l1 & 1)) return 0;
        if ((l1 & 3) == 1) return (l1 & 0xffffc0000000ull) | (iova & 0x3fffffff);
        const uint64_t *two = word + ((l1 & kAddressBits) - pa) / 8, l2 = two[(iova >> 21) & 511];
        if (level) *level = 2;
        if (!(l2 & 1)) return 0;
        if ((l2 & 3) == 1) return (l2 & 0xffffffe00000ull) | (iova & 0x1fffff);
        const uint64_t *three = word + ((l2 & kAddressBits) - pa) / 8, l3 = three[(iova >> 12) & 511];
        if (level) *level = 3;
        return (l3 & 3) == 3 ? (l3 & kAddressBits) | (iova & 0xfff) : 0;
    }
};

// Which surface is in which window. A busy window is on the screen or on its way there: it is never given to another surface.
struct Windows {
    struct Slot {const void *key; uint64_t used; uint32_t pages;};
    Slot slot[kWindows];
    uint64_t clock;
    uint32_t busy;                                                  // a bit for each window

    int find(const void *key) const
    {
        for (unsigned w = 0; key && w < kWindows; ++w)
            if (slot[w].key == key) return int(w);
        return -1;
    }
    int pick() const                                                // an empty one, else the one unused for longest that is not busy; -1: none
    {
        int best = -1;
        for (unsigned w = 0; w < kWindows; ++w) {
            if (busy >> w & 1) continue;
            if (!slot[w].key) return int(w);
            if (best < 0 || slot[w].used < slot[best].used) best = int(w);
        }
        return best;
    }
    void take(unsigned w, const void *key, uint32_t pages) {slot[w] = {key, ++clock, pages};}
    void touch(unsigned w) {slot[w].used = ++clock;}
    static uint32_t iova(unsigned w, uint64_t offset) {return kWindowBase + w * kWindowBytes + uint32_t(offset);}
};

// Whether the pipe can read a picture as it is: the whole surface at the mode's size, 8 bits each, a stride the register takes, and the
// rows within the surface and within one window.
enum Reason : uint8_t {kFits, kNotWhole, kHalf, kStride, kTooLarge, kReasons};
inline Reason fits(bool whole, bool half, uint64_t stride, uint32_t width, uint32_t height, uint64_t offset, uint64_t length)
{
    if (half) return kHalf;
    if (!whole) return kNotWhole;
    if (stride > kMostStride || (stride & 63) || stride < uint64_t(width) * 4) return kStride;
    const uint64_t used = offset + stride * height;
    if (used < offset || used > length || used > kWindowBytes) return kTooLarge;
    return kFits;
}
inline uint32_t pagesFor(uint64_t offset, uint64_t stride, uint32_t height) {return uint32_t((offset + stride * height + kPage - 1) / kPage);}

// When the controller has taken a picture up and does not read the one before any more: the flush bits are clear, the frame counter has
// moved since the flush, and the pipe names the new address in its status word. A pipe that has never named one is believed after two
// frames, unless it names the picture before (mzakamin-hub/UniXNU-iceland, dpo_latched; the fact behind it from this chip under Linux: the
// old picture was still read for a moment after the flush bits had cleared).
struct Latch {
    uint32_t frame, want, before;                                   // the frame counter at the flush; the address flushed, and the one before it
    bool named;                                                     // the pipe has once named an address it was given

    void flushed(uint32_t frameNow, uint32_t address) {frame = frameNow, before = want, want = address;}
    bool done(uint32_t frameNow, bool flushClear, uint32_t reading)
    {
        if (frameNow == frame || !flushClear) return false;
        if (reading == want) return named = true;
        if (named || (before && reading == before)) return false;
        return frameNow - frame >= 2;
    }
};

}  // namespace baldur_dp_direct

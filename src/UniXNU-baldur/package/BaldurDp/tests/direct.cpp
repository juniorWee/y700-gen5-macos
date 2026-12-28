// SPDX-License-Identifier: BSD-2-Clause-Patent
// BaldurDpDirect.h: the table as the SMMU would walk it, the windows, what fits, and the latch rule. Built by run.sh.
#include "../BaldurDpDirect.h"
#include <stdio.h>
#include <stdlib.h>
#include <vector>
#define CHECK(x) do { if (!(x)) { printf("direct, line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

using namespace baldur_dp_direct;

int main()
{
    std::vector<uint64_t> memory(kTablePages * kPage / 8 + kPage / 8);
    Table t = {reinterpret_cast<uint64_t *>((reinterpret_cast<uintptr_t>(memory.data()) + kPage - 1) & ~uintptr_t(kPage - 1)), 0x8c4000000ull};
    t.build();
    CHECK(kTablePages == 131 && kPagesPerWindow == 16384 && kTablesPerWindow == 32 && kWindowBase + kWindows * kWindowBytes <= kIdentityBegin);
    unsigned level = 0;
    for (uint64_t a : {0x80000000ull, 0xba000000ull, 0xbe000000ull, 0xc0000000ull, 0xfc800000ull + 0x3b8, 0xffffffffull})   // low memory one to one
        CHECK(t.walk(uint32_t(a), &level) == a && level == 1);
    for (uint32_t a : {0u, 0x1000u, 0x3fffffffu}) CHECK(t.walk(a, &level) == 0 && level == 1);           // below the windows: a fault
    for (uint32_t a : {0x50000000u, 0x7fffffffu}) CHECK(t.walk(a, &level) == 0 && level == 2);           // between them and the memory: a fault
    const uint64_t black = t.pageAt(kTablePages - 1);
    for (uint32_t a : {kWindowBase, kWindowBase + 0x123456u, kWindowBase + kWindows * kWindowBytes - 1})  // empty windows: the black page
        CHECK(t.walk(a, &level) == black + (a & 0xfff) && level == 3);
    CHECK((t.page(0)[2] & 0xfff) == (kBits | 1) && t.page(0)[0] == 0 && (t.page(0)[1] & 3) == 3 && (t.page(0)[1] & kAddressBits) == t.pageAt(1));
    for (uint32_t i = 0; i < kTablePages - 1; ++i)                  // every word points inside the tables or at memory, none is left over
        for (uint32_t k = 0; k < kPage / 8; ++k) {
            const uint64_t w = t.page(i)[k];
            if (i == 0) CHECK(k == 0 || k >= 4 ? !w : w);
            else if (i == 1) CHECK(k < kWindows * kTablesPerWindow ? (w & 3) == 3 && (w & kAddressBits) >= t.pageAt(2) && (w & kAddressBits) < black : !w);
            else CHECK((w & 0xfff) == (kBits | 3) && (w & kAddressBits) == black);
        }

    std::vector<uint64_t> pages;                                    // a surface of 16 KiB pages, scattered high up, into window 2
    for (uint32_t i = 0; i < 8100; ++i) pages.push_back(0x8c0000000ull + uint64_t(i / 4) * 0x50000 + (i % 4) * 0x1000);
    CHECK(t.fill(2, pages.data(), uint32_t(pages.size())));
    for (uint32_t i = 0; i < pages.size(); i += 97) CHECK(t.walk(Windows::iova(2, uint64_t(i) * kPage + 0x234), &level) == pages[i] + 0x234 && level == 3);
    CHECK(t.walk(Windows::iova(2, pages.size() * kPage)) == black && t.walk(Windows::iova(2, kWindowBytes - 1)) == black + 0xfff);
    CHECK(t.walk(Windows::iova(1, 0)) == black && t.walk(Windows::iova(3, 0)) == black && t.walk(0xbe000000u) == 0xbe000000u);
    CHECK((t.page(Table::level3(2, 0))[0] & 0xfff) == (kBits | 3) && (t.page(Table::level3(2, 0))[0] & kAddressBits) == pages[0]);
    CHECK(!t.fill(4, pages.data(), 1) && !t.fill(0, pages.data(), kPagesPerWindow + 1) && !t.fill(0, nullptr, 1) && t.fill(0, nullptr, 0));
    std::vector<uint64_t> full;                                     // a window filled to the last page
    for (uint32_t i = 0; i < kPagesPerWindow; ++i) full.push_back(0x900000000ull + uint64_t(i) * kPage);
    CHECK(t.fill(3, full.data(), kPagesPerWindow) && t.walk(Windows::iova(3, kWindowBytes - 1)) == 0x900000000ull + uint64_t(kWindowBytes) - 1);
    CHECK(t.fill(2, nullptr, 0) && t.walk(Windows::iova(2, 0x234)) == black + 0x234);
    uint32_t offset = 0, bytes = 0;
    Table::filled(2, &offset, &bytes);
    CHECK(offset == Table::level3(2, 0) * kPage && bytes == kTablesPerWindow * kPage && offset + bytes == Table::level3(3, 0) * kPage);
    Table::filled(3, &offset, &bytes);
    CHECK(offset + bytes == (kTablePages - 1) * kPage);
    CHECK(pagesFor(0, 15360, 2160) == (15360 * 2160 + kPage - 1) / kPage && pagesFor(0x4000, 15360, 2160) == (0x4000 + 15360 * 2160 + kPage - 1) / kPage);

    Windows w = {};                                                 // empty first, then the one unused for longest, never a busy one
    const void *keys[] = {&w, &t, &memory, &pages};
    CHECK(w.pick() == 0 && w.find(nullptr) < 0 && w.find(keys[0]) < 0);
    w.take(0, keys[0], 10);
    CHECK(w.find(keys[0]) == 0 && w.find(keys[1]) < 0 && w.pick() == 1);
    w.take(1, keys[1], 10), w.take(2, keys[2], 10), w.take(3, keys[3], 10);
    CHECK(w.pick() == 0);
    w.touch(0);
    CHECK(w.pick() == 1);
    w.busy = 1u << 1 | 1u << 2;
    CHECK(w.pick() == 3);
    w.busy = 0xf;
    CHECK(w.pick() < 0);
    w.busy = 0;
    w.take(1, keys[1], 20);
    CHECK(w.pick() == 2 && w.slot[1].pages == 20 && Windows::iova(3, 0x1000) == kWindowBase + 3 * kWindowBytes + 0x1000);

    CHECK(fits(true, false, 15360, 3840, 2160, 0, 15360ull * 2160) == kFits);
    CHECK(fits(true, false, 15424, 3840, 2160, 0x4000, 15424ull * 2160 + 0x4000) == kFits);
    CHECK(fits(false, false, 15360, 3840, 2160, 0, 15360ull * 2160) == kNotWhole);
    CHECK(fits(true, true, 30720, 3840, 2160, 0, 30720ull * 2160) == kHalf);
    CHECK(fits(true, false, 15361, 3840, 2160, 0, 15361ull * 2160) == kStride && fits(true, false, 15296, 3840, 2160, 0, 15360ull * 2160) == kStride);
    CHECK(fits(true, false, 65536, 3840, 2160, 0, 65536ull * 2160) == kStride && fits(true, false, 65472, 3840, 1024, 0, 65472ull * 1024) == kFits);
    CHECK(fits(true, false, 15360, 3840, 2160, 0x1000, 15360ull * 2160) == kTooLarge);
    CHECK(fits(true, false, 32768, 8192, 2048, 0, 32768ull * 2048) == kFits && fits(true, false, 32768, 8192, 2049, 0, 32768ull * 2049) == kTooLarge);

    Latch l = {};
    l.flushed(100, 0x44000000);
    CHECK(!l.done(100, true, 0x44000000));                         // the same frame: never
    CHECK(!l.done(101, false, 0x44000000));                        // the flush bits still set
    CHECK(!l.done(101, true, 0xbe000000));                         // the old address, and the pipe has never named one: two frames
    CHECK(l.done(102, true, 0xbe000000) && !l.named);
    l.flushed(200, 0x48000000);
    CHECK(l.done(201, true, 0x48000000) && l.named);
    l.flushed(300, 0x4c000000);
    CHECK(!l.done(302, true, 0x48000000) && !l.done(310, true, 0x48000000) && l.done(303, true, 0x4c000000));   // named once: the address alone counts
    l.flushed(0xffffffffu, 0x44000000);
    CHECK(l.done(0, true, 0x44000000));
    Latch k = {};                                                   // a pipe that never names an address, but names the picture before: not believed
    k.flushed(10, 0xbe000000);
    k.flushed(20, 0x44000000);
    CHECK(!k.done(22, true, 0xbe000000) && !k.done(30, true, 0xbe000000) && !k.named);
    CHECK(k.done(22, true, 0x12345678) && !k.named);               // a word that is neither: believed after two frames
    CHECK(k.done(21, true, 0x44000000) && k.named);
    printf("direct: all passed\n");
    return 0;
}

// SPDX-License-Identifier: BSD-2-Clause-Patent
// The test of memory that macOS may get in addition (BaldurMorePages.cpp): what is written, how it is read back, and when a run counts as good. The
// memory itself is behind an interface, so that the host test (tests/more_pages.cpp) can put faults into it.
// After UniXNU-iceland (mzakamin-hub, patches/xnu-12377/0014, outside-memtest and iceram_more, BSD-2-Clause-Patent): the pattern out of the address, the
// look at DRAM instead of the caches, and the clock before the first atomic instruction.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace baldur_more {

constexpr uint32_t kPageBytes = 4096, kWords = kPageBytes / 8, kShown = 8;
constexpr uint64_t kKey = 0x5aa5c33c0ff0966dull;

// One value per address and one address per value: a word that lies at a second place too, or was written to the wrong one, tells where it belongs.
constexpr uint64_t patternAt(uint64_t pa) { return pa ^ (pa << 32) ^ kKey; }
constexpr uint64_t addressOf(uint64_t value)
{
    const uint64_t v = value ^ kKey, low = v & 0xffffffffull;
    return ((v >> 32) ^ low) << 32 | low;
}

struct Wrong {
    uint64_t at, got;
    uint32_t words;                             // of its page that differ
};

// One reading of all pages.
struct Reading {
    uint32_t looked = 0, differ = 0;
    Wrong wrong[kShown] = {};                   // the first pages that differ
};

struct Verdict {
    enum Kind { good, differs, refused, notMemory, blind, unfinished } kind;
    uint32_t pages;                             // that are the reason
};

// Memory: bool store(pa, value): one word, false when it is refused; void write(pa, value); uint64_t read(pa); void out(pa): the page leaves the caches,
// so that the next read comes from DRAM; bool quick(pa): a load takes as long as one from a cache; uint64_t swap(pa, value): one atomic instruction;
// void before(pa): called before the first swap of every 16 MiB.
template <class Memory> class PageTest {
    Memory &memory_;
    uint64_t base_;
    uint32_t pages_;
    uint8_t *bad_;                              // a bit a page, for the pages that differed at any reading
    uint32_t written_ = 0, refused_ = 0, slow_ = 0, swapped_ = 0, badPages_ = 0, readings_ = 0, short_ = 0;
    bool sees_ = false;

    uint64_t page(uint32_t n) const { return base_ + uint64_t(n) * kPageBytes; }

    uint32_t compare(uint64_t pa, uint64_t &at, uint64_t &got)
    {
        uint32_t wrong = 0;
        memory_.out(pa);
        for (uint32_t w = 0; w < kWords; ++w) {
            const uint64_t v = memory_.read(pa + 8 * w);
            if (v != patternAt(pa + 8 * w) && !wrong++) at = pa + 8 * w, got = v;
        }
        return wrong;
    }

public:
    static constexpr size_t bytesFor(uint32_t pages) { return (size_t(pages) + 7) / 8; }

    // bad: bytesFor(pages), all zero.
    PageTest(Memory &memory, uint64_t base, uint32_t pages, uint8_t *bad) : memory_(memory), base_(base), pages_(pages), bad_(bad) {}

    // Every word of every page; ends at the first page that refuses.
    bool write()
    {
        for (uint32_t n = 0; n < pages_; ++n) {
            const uint64_t pa = page(n);
            if (!memory_.store(pa, patternAt(pa))) {
                refused_ = pages_ - n;
                return false;
            }
            for (uint32_t w = 1; w < kWords; ++w) memory_.write(pa + 8 * w, patternAt(pa + 8 * w));
            memory_.out(pa);
            ++written_;
        }
        return true;
    }

    // The test of the test: one changed word in the last page has to be noticed, and to be gone afterwards.
    bool seesChange()
    {
        if (!pages_ || written_ != pages_) return false;
        const uint64_t pa = page(pages_ - 1), word = pa + 8 * (kWords - 1);
        uint64_t at = 0, got = 0;
        memory_.write(word, ~patternAt(word));
        const bool seen = compare(pa, at, got) == 1 && at == word && got == ~patternAt(word);
        memory_.write(word, patternAt(word));
        memory_.out(pa);
        return sees_ = seen && compare(pa, at, got) == 0;
    }

    // Whether it is memory as macOS needs it. The hypervisor can map a page uncached behind the kernel's back: loads and stores work there, but the first
    // atomic instruction ends macOS without a panic. The clock tells before that, so no page is swapped unless all were quick.
    bool isMemory()
    {
        if (!pages_ || written_ != pages_) return false;
        for (uint32_t n = 0; n < pages_; ++n) slow_ += !memory_.quick(page(n));
        if (slow_) return false;
        for (uint32_t n = 0; n < pages_; ++n) {
            const uint64_t pa = page(n), value = patternAt(pa);
            if (n % 4096 == 0) memory_.before(pa);
            memory_.out(pa);
            if (memory_.swap(pa, value) != value) return false;
            memory_.out(pa);
            ++swapped_;
        }
        return true;
    }

    Reading read()
    {
        Reading r;
        if (written_ != pages_) return r;
        for (uint32_t n = 0; n < pages_; ++n, ++r.looked) {
            uint64_t at = 0, got = 0;
            const uint32_t words = compare(page(n), at, got);
            if (!words) continue;
            if (r.differ < kShown) r.wrong[r.differ] = {at, got, words};
            ++r.differ;
            if (!(bad_[n / 8] >> (n % 8) & 1)) bad_[n / 8] |= uint8_t(1u << (n % 8)), ++badPages_;
        }
        ++readings_;
        return r;
    }

    uint32_t readings() const { return readings_; }

    // Good only if every step has been over every page, the test has shown that it sees a change, and there were at least `readings`.
    Verdict verdict(uint32_t readings) const
    {
        if (refused_) return {Verdict::refused, refused_};
        if (badPages_) return {Verdict::differs, badPages_};
        if (slow_) return {Verdict::notMemory, slow_};
        if (!pages_ || written_ != pages_ || !readings || readings_ < readings) return {Verdict::unfinished, pages_ - written_};
        if (!sees_) return {Verdict::blind, pages_};
        if (swapped_ != pages_) return {Verdict::notMemory, pages_ - swapped_};
        return {Verdict::good, pages_};
    }
};

// Seconds after the start at which the last reading has to begin, so that its lines are in the lab's reports: 30 s before they are collected; without a
// lab round at 770 s, where a round of 900 with 100 has it. Never before `earliest`.
constexpr uint32_t lastReadingAt(uint32_t lab, uint32_t collect, uint32_t earliest)
{
    const uint32_t reports = !lab ? 800 : lab > collect ? lab - collect : 0, at = reports > 30 ? reports - 30 : 0;
    return at > earliest ? at : earliest;
}

}  // namespace baldur_more

// SPDX-License-Identifier: BSD-2-Clause-Patent
// A few lines that outlive a restart without the flash: in Android's own crash record in the memory, its console part, in its own form (Linux
// fs/pstore/ram_core.c: a sign, where the next byte goes, how many there are, the text, then parity). After a stop Android shows them in
// /sys/fs/pstore/console-ramoops-0, and macOS's next start puts them into its log. For the moments in which nothing else can write: all cores but one
// stopped, the storage at rest. The parity is spoilt on purpose: Linux says "uncorrectable" and leaves the text alone, where old parity could "repair" it.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace baldur_words {

// hwinfo/live.dts: ramoops-region@0xc2000000, 0xc0000 long; qcom_ramoops: records 0x10000 each, console 0x40000, pmsg 0x40000, 16 bytes of parity.
constexpr uint64_t kPlace = 0xc2040000;                  // behind the four records
constexpr uint32_t kBytes = 0x40000, kSign = 0x43474244, kHead = 12, kBlock = 128, kParity = 16;
constexpr uint32_t kBlocks = (kBytes - kHead - kParity + kBlock + kParity - 1) / (kBlock + kParity);
constexpr uint32_t kRoom = kBytes - kHead - (kBlocks + 1) * kParity;            // for the text
constexpr char kOurs[] = "BALDUR last words\n";
constexpr uint32_t kOursBytes = sizeof kOurs - 1;

// Memory: rd(offset), wr(offset, value), 32 bits each.
template <typename Memory> class Page {
public:
    explicit constexpr Page(const Memory &memory) : m(memory) {}
    void begin()
    {
        for (uint32_t at = (kHead + kRoom) & ~3u; at < kBytes; at += 4) m.wr(at, 0xa5c3965au ^ at * 0x01000193u);
        used = 0;
        m.wr(0, kSign);
        for (uint32_t n = 0; n < kOursBytes; ++n) put(kOurs[n]);
        close();
        open = true;
    }
    // Nothing without a begin: a sleep that is called off on its way in has none, and its lines would open the record of the one before again.
    void say(const char *text)
    {
        if (!open) return;
        while (*text) put(*text++);
        put('\n');
        close();
    }
    // What an earlier run left, into TEXT with a 0 behind it, the end of it if there is too little room. 0: nothing of ours.
    uint32_t read(char *text, uint32_t size) const
    {
        const uint32_t from = m.rd(4), bytes = m.rd(8);
        if (m.rd(0) != kSign || from != bytes || bytes <= kOursBytes || bytes > kRoom || !size) return 0;
        for (uint32_t n = 0; n < kOursBytes; ++n) if (get(n) != kOurs[n]) return 0;
        uint32_t at = kOursBytes, n = 0;
        if (bytes - at > size - 1) at = bytes - (size - 1);
        while (at < bytes) text[n++] = get(at++);
        text[n] = 0;
        return n;
    }
    // Read once: the next start is not to tell the same again.
    void forget() { open = false, m.wr(8, 0), m.wr(4, 0); }
private:
    char get(uint32_t n) const { return char(m.rd((kHead + n) & ~3u) >> (kHead + n) % 4 * 8); }
    void put(char c)
    {
        if (used == kRoom) return;
        const uint32_t at = (kHead + used++) & ~3u, shift = (kHead + used - 1) % 4 * 8;
        m.wr(at, (m.rd(at) & ~(0xffu << shift)) | uint32_t(uint8_t(c)) << shift);
    }
    void close() { m.wr(4, used), m.wr(8, used); }        // after the text: a stop in between leaves the lines before it whole
    const Memory &m;
    uint32_t used = 0;
    bool open = false;
};

}  // namespace baldur_words

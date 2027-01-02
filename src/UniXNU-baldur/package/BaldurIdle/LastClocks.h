// SPDX-License-Identifier: BSD-2-Clause-Patent
// What of the chip's main clock controller still runs at the last moment of a sleep: the last core looks, just before it lets the chip go. Whoever forgot to give something back
// is named here, instead of being guessed from how the sleep ends. Offsets: Linux, gcc-kaanapali.c (all its branches with a status, the ones it never switches off, its power
// domains and PLLs) and tcsrcc-kaanapali.c (the crystal's clock for each PHY). Reads only, and only these two blocks, which always answer. For the lab (baldur-sleep-lab=1).
#pragma once
#include <stdint.h>

namespace baldur_last_clocks {

constexpr uint32_t kBranches[] = {
    0x10050, 0x10058, 0x10068, 0x1007c, 0x14004, 0x14014, 0x16004, 0x16014, 0x17004, 0x17020, 0x1703c, 0x17058, 0x17074, 0x18004, 0x18140, 0x1827c,
    0x18290, 0x183cc, 0x18508, 0x18644, 0x18780, 0x188bc, 0x1e004, 0x1e140, 0x1e27c, 0x1e3b8, 0x1e4f4, 0x23000, 0x23004, 0x23140, 0x23144, 0x23148,
    0x2315c, 0x23298, 0x2329c, 0x232a0, 0x232b4, 0x233f0, 0x233f4, 0x233f8, 0x2340c, 0x23548, 0x2354c, 0x23550, 0x23564, 0x26004, 0x26008, 0x2600c,
    0x26010, 0x26014, 0x26028, 0x2603c, 0x27004, 0x27008, 0x2701c, 0x27030, 0x32004, 0x32008, 0x3200c, 0x32010, 0x32014, 0x32018, 0x3202c, 0x32040,
    0x33004, 0x33008, 0x3300c, 0x38004, 0x39018, 0x39028, 0x3902c, 0x39068, 0x3906c, 0x39070, 0x39090, 0x39094, 0x64000, 0x65000, 0x66000, 0x6b018,
    0x6b01c, 0x6b020, 0x6b030, 0x6b040, 0x6b044, 0x6b054, 0x6b064, 0x6b074, 0x71004, 0x71008, 0x71010, 0x77018, 0x77028, 0x7702c, 0x77030, 0x7706c,
    0x7707c, 0x770bc, 0x770d8, 0x770f0, 0x9f004, 0x9f008, 0x9f01c, 0x9f024, 0xa0004, 0xa8004, 0xa8140, 0xa827c, 0xa83b8, 0xa84f4, 0xa8630, 0xa876c,
    0xa8770, 0xa8774, 0xa8778, 0xa9004, 0xa9140, 0xa927c, 0xa93b8, 0xa94f4,
};
constexpr uint32_t kDomains[] = {0x6b004, 0x6c000, 0x77004, 0x9e000, 0x39004, 0x50018};       // PCIe 0 and its PHY, storage and its PHY, USB and its PHY
constexpr uint32_t kPlls[] = {0x0000, 0x1000, 0x4000, 0x7000, 0x9000};
constexpr uint32_t kReferences[] = {0x44, 0x4c, 0x54, 0x5c};                                  // from 0x1fd5000, bit 0: PCIe 0, USB 3, storage, USB 2
constexpr uint64_t kTcsr = 0x1fd5000;
constexpr unsigned kCount = sizeof kBranches / sizeof kBranches[0], kDomainCount = sizeof kDomains / sizeof kDomains[0], kPllCount = sizeof kPlls / sizeof kPlls[0];
constexpr uint32_t kStands = 1u << 31, kDomainOn = 1u << 31, kPllActive = 1u << 30;

struct Seen { bool taken; uint32_t runs[(kCount + 31) / 32]; uint8_t domains, plls, references; };

template <typename Chip> void note(const Chip &chip, Seen &seen)
{
    seen = {};
    for (unsigned n = 0; n < kCount; ++n) if (!(chip.gcc(kBranches[n]) & kStands)) seen.runs[n / 32] |= 1u << n % 32;
    for (unsigned n = 0; n < kDomainCount; ++n) if (chip.gcc(kDomains[n]) & kDomainOn) seen.domains |= uint8_t(1u << n);
    for (unsigned n = 0; n < kPllCount; ++n) if (chip.gcc(kPlls[n]) & kPllActive) seen.plls |= uint8_t(1u << n);
    for (unsigned n = 0; n < 4; ++n) if (chip.tcsr(kReferences[n]) & 1u) seen.references |= uint8_t(1u << n);
    seen.taken = true;
}

// The next offsets that ran, as text, at most as many as fit; FROM moves on. False: there are no more.
inline bool row(const Seen &seen, unsigned &from, char *text, unsigned bytes)
{
    unsigned at = 0;
    for (; from < kCount && at + 8 < bytes; ++from) {
        if (!(seen.runs[from / 32] >> from % 32 & 1u)) continue;
        text[at++] = ' ';
        bool begun = false;
        for (int shift = 16; shift >= 0; shift -= 4) {
            const unsigned digit = kBranches[from] >> shift & 15u;
            if (!digit && !begun && shift) continue;
            begun = true, text[at++] = "0123456789abcdef"[digit];
        }
    }
    text[at] = 0;
    return at != 0;
}

}  // namespace baldur_last_clocks

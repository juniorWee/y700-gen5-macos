// SPDX-License-Identifier: BSD-2-Clause-Patent
// PlainIo.h: what the compiler makes of our register loops, read from the machine code itself. The hypervisor answers for the address units' registers, and
// only a plain load or store tells it what to answer: none that moves its pointer on, none that takes two words at once.
#include "../PlainIo.h"
#include "../../adreno840/GpuKept.h"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#define CHECK(x) ((x) ? void() : (std::printf("line %d: %s\n", __LINE__, #x), std::exit(1)))

static uint32_t space[0x22000 / 4];             // an address unit: 4 KiB pages, its banks at 0x20000
template <uint32_t (*Load)(uintptr_t), void (*Store)(uintptr_t, uint32_t)> struct Unit {
    uintptr_t at;
    uint32_t cc(uint32_t offset) { return offset == baldur_gpu_kept::kDomainState ? baldur_gpu_kept::kIsOn : 0; }
    uint32_t rd(uint32_t offset) { return Load(at + offset); }
    void wr(uint32_t offset, uint32_t value) { Store(at + offset, value); }
    void us(unsigned) {}
    uint64_t now() { return 5; }
    uint64_t time() { return 7; }
    void time(uint64_t) {}
    bool wake() { return true; }
};
static inline uint32_t bareLoad(uintptr_t at) { return *reinterpret_cast<volatile uint32_t *>(at); }
static inline void bareStore(uintptr_t at, uint32_t v) { *reinterpret_cast<volatile uint32_t *>(at) = v; }
using Plain = Unit<baldur_io::load32, baldur_io::store32>;
using Bare = Unit<bareLoad, bareStore>;
// What runs on the tablet's last core. It reads registers only: its own words are only written.
template <class P> constexpr auto noted = &baldur_gpu_kept::keep<P>;

// Loads of a word whose pointer moves: the processor does not describe them to the hypervisor. (Nor ldp, but no compiler makes one of two volatile reads.)
template <class P> static unsigned undescribed(const char *(*function)(P &, baldur_gpu_kept::Kept &))
{
    const uint32_t *code = reinterpret_cast<const uint32_t *>(function);
    unsigned found = 0;
    for (unsigned n = 0; n < 600; ++n) {
        const uint32_t w = code[n];
        if (w == 0xd65f03c0) return CHECK(n > 40), found;                       // ret, and it was the whole routine
        found += (w & 0xffe00400) == 0xb8400400;
    }
    CHECK(!"the function's end");
    return 0;
}

// No driver goes to an address unit's registers past PlainIo.h.
static void sources()
{
    const struct { const char *file, *never; } kRules[] = {
        {"package/adreno840/IcelandGpuPower.cpp", "*reinterpret_cast<volatile uint32_t *>(gSmmu.va"}, {"package/adreno840/IcelandGpuPower.cpp", "reinterpret_cast<volatile uint32_t *>(smmu.va"},
        {"package/BaldurPlatform/BaldurPlatform.h", "*reinterpret_cast<volatile uint32_t *>"}};
    for (const auto &rule : kRules) {
        std::ifstream in(rule.file);
        std::stringstream text;
        text << in.rdbuf();
        CHECK(text.str().size() > 200);
        if (text.str().find(rule.never) != std::string::npos) std::printf("%s has its own %s\n", rule.file, rule.never), std::exit(1);
    }
}

int main()
{
    const uintptr_t at = reinterpret_cast<uintptr_t>(space);
    space[0x20 / 4] = 24, space[0x24 / 4] = 0x40000015;                         // as on the tablet: 24 streams, 32 pages before the banks
    for (unsigned n = 0; n < 24; ++n) space[(0xc00 + 4 * n) / 4] = 0x20000 + n;
    space[0x20000 / 4] = 0x167;
    Plain p = {at};
    static baldur_gpu_kept::Kept kept;
    CHECK(!baldur_gpu_kept::keep(p, kept) && kept.known && kept.streams == 24 && kept.banks == 0x20000 && kept.s2cr[23] == 0x20017);
    CHECK(!baldur_gpu_kept::lost(p, kept, true));
    baldur_io::store32(at + 0x40, 0x12345678), baldur_io::store16(at + 0x44, 0xabcd), baldur_io::store8(at + 0x46, 0xef);
    CHECK(baldur_io::load32(at + 0x40) == 0x12345678 && baldur_io::load16(at + 0x44) == 0xabcd && baldur_io::load8(at + 0x46) == 0xef);
    Bare b = {at};
    CHECK(!noted<Plain>(p, kept) && !noted<Bare>(b, kept) && kept.s2cr[7] == 0x20007);
    CHECK(!undescribed(noted<Plain>));
    std::printf("plain loads only; with a bare volatile this compiler makes %u the hypervisor cannot answer\n", undescribed(noted<Bare>));
    sources();
    std::puts("PASS plain_io");
}

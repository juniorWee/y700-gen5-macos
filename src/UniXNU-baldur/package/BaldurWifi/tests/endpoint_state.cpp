// SPDX-License-Identifier: BSD-2-Clause-Patent
// EndpointState.h against a chip that forgets with a reset, like the real one, and against the radio core, which programs its messages once.
#include "../EndpointState.h"
#include <cstdio>
#include <map>
using namespace baldur_link;
static unsigned checks, bad;
#define CHECK(what) (++checks, (what) ? (void)0 : (void)(++bad, printf("line %d: %s\n", __LINE__, #what)))

constexpr uint32_t kPcie = 0x70, kMsi = 0x50, kTarget = 0xb0000000u;
struct Chip {
    std::map<uint32_t, uint32_t> words;
    bool there = true, deaf = false;
    uint32_t deafAt = 0;                                            // only this word
    uint32_t capability;
    explicit Chip(bool wide = true) : capability(wide ? 0x018a7005u : 0x000a7005u) { reset(); }
    void reset() { words = {{kMsi, capability}, {kPcie + 0x08, 0x00102810u}, {kPcie + 0x28, 0}}; }
    uint32_t read(uint32_t at) { return there ? words[at] : ~0u; }
    void write(uint32_t at, uint32_t value) { if (there && !deaf && at != deafAt) words[at] = at == kPcie + 0x08 ? (words[at] & 0xffff0000u & ~value) | (value & 0xffff) : value; }
    // The radio core: pci_alloc_irq_vectors, once; ath12k_pci_msi_config, with every start of the firmware.
    void probe()
    {
        const bool wide = capability >> 23 & 1;
        write(kMsi + 4, kTarget);
        if (wide) write(kMsi + 8, 0);
        write(kMsi + (wide ? 12 : 8), 0);
        write(kMsi, (capability & 0xff8fffffu) | 5u << 20 | 1u << 16);
        write(kPcie + 0x08, 0x283f);
        write(kPcie + 0x28, 0x0409);
    }
    void messages(bool on) { write(kMsi, on ? read(kMsi) | 1u << 16 : read(kMsi) & ~(1u << 16)); }
    uint32_t firstMessage() { return read(kMsi) >> 16 & 1 ? read(kMsi + 4) : ~0u; }
};

int main()
{
    for (bool wide : {true, false}) {
        Chip chip(wide);
        EndpointState state;
        CHECK(!state.restore(chip));                            // nothing known: the chip must not be used
        state.save(chip, kPcie, kMsi);
        CHECK(!state.known());                                  // before the core has told it its address
        chip.probe();
        CHECK(chip.firstMessage() == kTarget);
        state.save(chip, kPcie, kMsi);
        CHECK(state.known() && state.target() == kTarget);
        for (unsigned round = 0; round < 3; ++round) {
            chip.messages(false);
            state.save(chip, kPcie, kMsi);                      // on the way down, messages already off
            chip.reset();
            {
                Chip without = chip;
                without.messages(true);
                CHECK(without.firstMessage() == 0);             // what stopped the machine
            }
            CHECK(state.restore(chip) && chip.firstMessage() == ~0u);       // still off
            {
                Chip early = chip;                              // the core was faster than the look after the reset, which comes each 100 ms
                early.reset(), early.messages(true);
                CHECK(state.restore(early) && early.firstMessage() == kTarget);
                early.reset(), early.messages(true), early.deafAt = kMsi + 4;
                CHECK(!state.restore(early) && early.firstMessage() == ~0u);    // no address: none
            }
            chip.messages(true);
            CHECK(chip.firstMessage() == kTarget && (chip.read(kMsi) >> 20 & 7) == 5);
            CHECK((chip.read(kPcie + 0x08) & 0xffff) == 0x283f && chip.read(kPcie + 0x28) == 0x0409);
            CHECK(chip.read(kPcie + 0x08) >> 16 == 0x0010);     // no status bit is cleared by the way
        }
        chip.reset();
        state.save(chip, kPcie, kMsi);                          // a chip that has just forgotten teaches nothing
        chip.there = false;
        state.save(chip, kPcie, kMsi);
        chip.there = true;
        CHECK(state.known() && state.target() == kTarget && state.restore(chip));
        chip.reset();
        chip.deaf = true;
        CHECK(!state.restore(chip));
        chip.deaf = false;
        for (uint32_t at = kMsi + 4; at <= kMsi + (wide ? 12u : 8u); at += 4) {         // one word of them is not taken, and it matters
            chip.reset();
            chip.words[at] = 0x77;
            chip.deafAt = at;
            CHECK(!state.restore(chip));
            chip.deafAt = 0;
            CHECK(state.restore(chip));
        }
    }
    printf("endpoint state: %u checks, %u bad\n", checks, bad);
    return bad != 0;
}

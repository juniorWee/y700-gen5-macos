// SPDX-License-Identifier: BSD-2-Clause-Patent
// The system cache of the SM8850P (LLCC, version 6), which stands between everything on the chip and the memory: its registers, and the order in which
// a slice is set up and switched on. The accesses themselves come from the caller (BaldurLlcc.cpp, or a model in tests/llcc_slices.cpp).
// Facts from Linux's llcc-qcom.c (kaanapali_data, _qcom_llcc_cfg_program_v6, llcc_update_act_ctrl) and a8xx_gpu.c (a8xx_llc_activate); the code is
// written anew. That it is worth having, and that it has to happen before the audio DSP starts: yzddmr6_onepluspad-2pro-macos 13545f4, e85bb83, 293672d
// (SM8750). That only this one view of the registers can be read here: UniXNU-iceland's hakios_iceland_llcc.c (the same chip, OnePlus Pad 4): in it a
// read is the OR of all banks and a write goes to all of them; the AND view, with which Linux waits for the last bank, stops the kernel under Gunyah.
#pragma once
#include <stdint.h>

namespace baldur_llcc {

constexpr uint64_t kView = 0x34800000;                          // live.dts, cache-controller@31800000: llcc_broadcast_or_base
constexpr uint32_t kViewBytes = 0x65000, kPage = 0x1000;
constexpr uint32_t kBanks = 4;                                  // llcc0_base to llcc3_base there
constexpr uint32_t kVersion = 0x64000, kStatus0 = 0x6400c;      // the latter's top four bits: how many banks

// A slice: a client's share. What nobody switched on is not cached.
struct Slice {
    const char *name;
    uint32_t id, kib;
    bool fixed, writes, writesCacheable, stale;                 // Linux's fixed_size, write_scid_en, write_scid_cacheable_en, stale_en
    uint32_t level;                                             // from which baldur-llcc on
};
constexpr Slice kSlices[] = {
    {"processors", 1, 5120, false, true, false, true, 2},
    {"GPU", 9, 5632, true, false, true, false, 3},
    {"GPU's page tables", 11, 512, true, false, false, false, 3},
    {"page tables", 18, 768, true, false, false, false, 2},
    {"write cache", 31, 512, true, false, false, false, 2},
};
constexpr uint32_t kGpuSlice = 9;

// ---- registers ----

constexpr uint32_t controlAt(uint32_t id) { return id * 0x1000; }
constexpr uint32_t statusAt(uint32_t id) { return id * 0x1000 + 4; }
constexpr uint32_t doneAt(uint32_t id) { return id * 0x1000 + 8; }
constexpr uint32_t kActivate = 1u << 1, kTrigger = 1u << 0;     // control
constexpr uint32_t kOn = 1u << 0, kOff = 1u << 1, kDone = 1u << 4;      // status

constexpr uint32_t kFields = 4;                                 // reserved ways, ways it may also use, how it behaves, how large it is in each bank
constexpr uint32_t fieldAt(uint32_t id, uint32_t field)
{
    constexpr uint32_t at[kFields] = {0x41000, 0x41008, 0x41010, 0x41014};
    return at[field] + 64 * id;
}
constexpr uint32_t fieldOf(const Slice &s, uint32_t field, uint32_t banks)
{
    switch (field) {
    case 0: return 0;
    case 1: return ~0u;
    case 2: return 1u << 12 | (s.fixed ? 1u << 8 : 0);          // priority 1; an ordinary cache that looks in all ways
    default: return s.kib * 1024 / banks / 64;                  // lines
    }
}

constexpr uint32_t kSwitches = 10;                              // registers with a bit for every slice
constexpr uint32_t switchAt(uint32_t n)
{
    constexpr uint32_t at[kSwitches] = {0x42080, 0x42088, 0x42008, 0x42010, 0x42018, 0x42020, 0x42028, 0x42030, 0x42038, 0x42040};
    return at[n];
}
constexpr bool switchOf(const Slice &s, uint32_t n)             // the ones not named are off for all slices here
{
    switch (n) {
    case 0: return s.writes;
    case 1: return s.writesCacheable;
    case 2: return s.stale;
    case 4: return true;                                        // mru_uncap_en
    case 9: return true;                                        // vict_prio
    default: return false;
    }
}
constexpr uint32_t withBit(uint32_t word, uint32_t id, bool on) { return on ? word | 1u << id : word & ~(1u << id); }

constexpr bool isOn(uint32_t status) { return (status & (kOn | kOff)) == kOn; }

// How many banks to count with; 0: what the register says cannot be right for this chip, better nothing is written.
constexpr uint32_t banksFrom(uint32_t status0)
{
    const uint32_t said = status0 >> 28;
    return said == kBanks || !said ? kBanks : 0;
}

// The GPU's two registers that put a slice's number on its traffic (GBIF_SCACHE_CNTL1 and 0).
constexpr uint32_t gpuTag1(uint32_t id) { return id | id << 6 | id << 12 | id << 18 | id << 24; }
constexpr uint32_t gpuTag0(uint32_t id) { return id << 10 | id << 16 | id << 22 | 1u << 8; }

// ---- switching one on ----

enum class Outcome { on, wasOn, notTaken, noAnswer };           // notTaken: a written value does not come back, nothing was switched
struct Result {
    Outcome outcome;
    uint32_t before, after, polls;                              // the status; microseconds
    uint32_t at, want, got;                                     // the first register that did not take its value
};

// IO: uint32_t read(uint32_t at); void write(uint32_t at, uint32_t value); void wait(uint32_t microseconds). BANKS is not 0.
template <typename Io> bool isSetUp(Io &io, const Slice &s, uint32_t banks, Result *r)
{
    for (uint32_t f = 0; f < kFields; ++f) {
        r->at = fieldAt(s.id, f), r->want = fieldOf(s, f, banks), r->got = io.read(r->at);
        if (r->got != r->want) return false;
    }
    for (uint32_t n = 0; n < kSwitches; ++n) {
        r->at = switchAt(n), r->got = io.read(r->at), r->want = withBit(r->got, s.id, switchOf(s, n));
        if (r->got != r->want) return false;
    }
    r->at = r->want = r->got = 0;
    return true;
}

template <typename Io> Result activate(Io &io, const Slice &s, uint32_t banks)
{
    Result r = {};
    r.before = r.after = io.read(statusAt(s.id));
    if (isOn(r.before) && isSetUp(io, s, banks, &r)) return r.outcome = Outcome::wasOn, r;
    for (uint32_t f = 0; f < kFields; ++f) io.write(fieldAt(s.id, f), fieldOf(s, f, banks));
    for (uint32_t n = 0; n < kSwitches; ++n) {
        const uint32_t now = io.read(switchAt(n)), want = withBit(now, s.id, switchOf(s, n));
        if (now != want) io.write(switchAt(n), want);
    }
    if (!isSetUp(io, s, banks, &r)) return r.outcome = Outcome::notTaken, r;
    io.write(controlAt(s.id), kActivate | kTrigger);
    io.write(controlAt(s.id), kActivate);
    const auto finished = [](uint32_t status) { return (status & kDone) && !(status & kOff); };
    while (!finished(r.after = io.read(statusAt(s.id)))) {
        if (r.polls == 100) return r.outcome = Outcome::noAnswer, r;    // Linux's limit
        io.wait(1);
        ++r.polls;
    }
    // This view says so as soon as one bank is done. The others get the time Linux allows for all of them before the mark is taken away.
    io.wait(100);
    for (uint32_t n = 0; n < 2 && (io.read(statusAt(s.id)) & kDone); ++n) {
        io.write(doneAt(s.id), 1);
        io.wait(1);
    }
    r.after = io.read(statusAt(s.id));
    r.outcome = r.after & kOff ? Outcome::noAnswer : Outcome::on;
    return r;
}

}  // namespace baldur_llcc

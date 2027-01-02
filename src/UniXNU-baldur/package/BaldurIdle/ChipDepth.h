// SPDX-License-Identifier: BSD-2-Clause-Patent
// How deep the cores, their clusters and the whole block have REALLY rested, by the chip's own count. The hypervisor's "granted" says only that it took the wish.
//
// Two sources, read only:
//   - the shared memory's item 631, "apss" of Linux's qcom_stats.c: how often the whole block slept, and for how long, in ticks of the 19.2 MHz counter. The other
//     processors of the chip keep the same count in the part they share with us (kOthers): the main supply goes off only while all of them sleep;
//   - the control processor's table, qcom,cpuss-telemetry: a name and a number for each core (c4ent_2N), cluster (cl5ent_1N) and the block (ss3ent_0), and the
//     time in milliseconds (..tnr_..). Its place is asked for with one SCMI message (protocol 0x80, GET_PARAM); layout as in Qualcomm's cpuss_telemetry.h, but the
//     numbers of the entries differ between their published driver and this tablet, so they are looked up by name.
// Android here, dark and with the cable in, half a minute after its start: 236 times and 2.8 s of 25 in both.
#pragma once
#include <stdint.h>
#include "QcomSmem.h"

namespace baldur_depth {

struct Rest { uint32_t times; uint64_t ms; };

// A sleep in which the block was asked to go down and never did. Only the chip's own count tells: the hypervisor says "granted" then too, the cores stand still, and the
// tablet wakes up as if all were well. On 31 December 2026 such a sleep (granted 3 times, down 0 times) looked like a way back that had been found.
inline bool stayedUp(bool counted, const Rest &before, const Rest &after) { return counted && after.times == before.times; }

constexpr uint16_t kBlockItem = 631;
constexpr uint64_t kTicksPerMs = 19200;

struct Other { const char *name; uint16_t item, host; };
constexpr Other kOthers[] = {{"sound", 606, 2}, {"its island", 613, 2}, {"charger", 607, 19}, {"compute", 607, 5}, {"graphics", 609, 0}, {"display", 610, 0}};
constexpr unsigned kOtherCount = sizeof kOthers / sizeof *kOthers;
constexpr unsigned kCharger = 2;                                                  // of kOthers
struct Sleep { Rest rest; bool known, now; };                                   // now: it sleeps at this moment, and that is counted up to NOW

// A count of the shared memory. False: the firmware keeps no such item (yet). As in Linux's qcom_smem_get, a host with a part of its own has it only there.
inline bool counted(const QcomSmem &smem, uint16_t host, uint16_t item, uint64_t now, Rest &out, bool *asleep = nullptr)
{
    QcomSmemPartition part;
    uint32_t at, size;
    const bool own = host != QCOM_SMEM_HOST_GLOBAL && host != QCOM_SMEM_HOST_APPS && !qcom_smem_partition(&smem, QCOM_SMEM_HOST_APPS, host, &part);
    if (!own && qcom_smem_partition(&smem, QCOM_SMEM_HOST_GLOBAL, QCOM_SMEM_HOST_GLOBAL, &part)) return false;
    if (qcom_smem_find(&smem, &part, item, &at, &size) || size < 32 || at & 3) return false;
    const auto wide = [&](uint32_t o) { return qcom_smem_read32(&smem, at + o) | uint64_t(qcom_smem_read32(&smem, at + o + 4)) << 32; };
    const uint64_t entered = wide(8), left = wide(16), whole = wide(24);        // u32 type, count; u64 entered, left, altogether
    const bool in = entered > left;
    out.times = qcom_smem_read32(&smem, at + 4);
    out.ms = (whole + (in && now > entered ? now - entered : 0)) / kTicksPerMs;
    if (asleep) *asleep = in;
    return true;
}
inline bool block(const QcomSmem &smem, Rest &out) { return counted(smem, QCOM_SMEM_HOST_GLOBAL, kBlockItem, 0, out); }

// ---- the control processor's table ----

constexpr uint32_t kProtocol = 0x80, kGetParam = 0x11;
constexpr uint32_t kWhere[4] = {0, 0x45545259, 0x454c454d, 0};                  // extended id; the algorithm's name, low and high word; parameter 0: the address

constexpr unsigned kCores = 8, kClusters = 2, kPlaces = kCores + kClusters + 1, kBlock = kPlaces - 1;
constexpr uint32_t kHeaderBytes = 48, kNameBytes = 16, kValueBytes = 8, kMostCounters = 256;

// The processor's own memory, where the messages to it lie too (the tablet's answer, 29 December 2026: 0x1d83b800, 14 KB behind them), and the two areas of the
// main memory that the device tree sets aside for these processors.
inline bool theirs(uint64_t pa, uint64_t bytes)
{
    const auto within = [&](uint64_t from, uint64_t size) { return pa >= from && bytes <= size && pa - from <= size - bytes; };
    return !(pa & 7) && (within(0x1d838000, 0x8000) || within(0x81200000, 0x200000) || within(0x81f00000, 0x100000));
}

struct Table {
    uint64_t names = 0, values = 0;
    uint32_t counters = 0;
    uint16_t times[kPlaces], ms[kPlaces];                                       // each place's entries: 8 cores in c4, 2 clusters in cl5, the block in ss3
};

// HEAD.rd(offset) from the address the processor told. nullptr: fine.
template <typename Words> const char *header(const Words &head, Table &out)
{
    const auto wide = [&](uint32_t at) { return head.rd(at) | uint64_t(head.rd(at + 4)) << 32; };
    out.counters = head.rd(28);
    out.names = wide(32);
    out.values = wide(40);
    if (!out.counters || out.counters > kMostCounters) return "an odd number of counters";
    if (!theirs(out.names, out.counters * kNameBytes) || !theirs(out.values, out.counters * kValueBytes)) return "the counters are somewhere else than expected";
    return nullptr;
}

// NAMES.rd(offset) from the first name on. nullptr: every place has both its entries.
template <typename Words> const char *entries(const Words &names, Table &t)
{
    constexpr uint16_t kNone = 0xffff;
    for (unsigned p = 0; p < kPlaces; ++p) t.times[p] = t.ms[p] = kNone;
    for (uint32_t i = 0; i < t.counters; ++i) {
        char name[kNameBytes + 1] = {};
        for (uint32_t b = 0; b < kNameBytes; ++b) name[b] = char(names.rd(i * kNameBytes + (b & ~3u)) >> 8 * (b & 3));
        const auto is = [&](const char *level, const char *what, char kind, int number) {
            const char *n = name;
            for (; *level; ++level, ++n) if (*n != *level) return false;
            for (; *what; ++what, ++n) if (*n != *what) return false;
            if (*n++ != '_' || *n++ != kind) return false;
            return number < 0 ? !*n : n[0] == char('0' + number) && !n[1];
        };
        for (unsigned p = 0; p < kPlaces; ++p) {
            const bool core = p < kCores, all = p == kBlock;
            const char *level = core ? "c4" : all ? "ss3" : "cl5";
            const char kind = core ? '2' : all ? '0' : '1';
            const int number = core ? int(p) : all ? -1 : int(p - kCores);
            if (is(level, "ent", kind, number)) t.times[p] = uint16_t(i);
            else if (is(level, "tnr", kind, number)) t.ms[p] = uint16_t(i);
        }
    }
    for (unsigned p = 0; p < kPlaces; ++p) if (t.times[p] == kNone || t.ms[p] == kNone) return "not all the names we know";
    return nullptr;
}

// All places from one moment: the processor counts match_sequence (offset 8) up before and after it writes, so an odd or changed one means again.
template <typename Words> bool read(const Words &head, const Words &values, const Table &t, Rest (&out)[kPlaces])
{
    for (unsigned n = 0; n < 200; ++n) {
        const uint32_t before = head.rd(8);
        if (before & 1) continue;
        for (unsigned p = 0; p < kPlaces; ++p) {
            out[p].times = values.rd(t.times[p] * kValueBytes);
            out[p].ms = values.rd(t.ms[p] * kValueBytes) | uint64_t(values.rd(t.ms[p] * kValueBytes + 4)) << 32;
            if (out[p].ms == ~0ull) out[p] = {0, 0};                            // -1: never counted
        }
        if (head.rd(8) == before) return true;
    }
    return false;
}

}  // namespace baldur_depth

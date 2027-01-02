// SPDX-License-Identifier: BSD-2-Clause-Patent
// Which requests to the power controller stand while all cores rest, for the log. Read only: nothing is taken back here.
//
// A request stands until its sender takes it back, and as long as one does, the chip's main supply and the memory stay on. The controller does not
// say which ones do. Ours are remembered (QcomRpmh.h). The boot program sent in our name too, and its last words are still in the request slots where none of
// ours went over them: ours use the first one or two of a slot's sixteen. A bus that is in neither list may be on or off. To take back what nobody can
// restore is how the tablet was lost on 2026-12-28 (QUP0 to QUP4, with Bluetooth at work), so these have to be known by name first.
#pragma once
#include <stdint.h>
#include "QcomRpmh.h"

namespace baldur_requests {

enum class From : uint8_t { Ours, Unsure, Boot, Nobody };               // Unsure: ours, without an answer
constexpr const char *kFrom[4] = {"ours", "ours, NOT acknowledged", "left by the boot program", "named by nobody"};
constexpr uint32_t kSlotsAt = 0xd00, kRunning = 3, kLast = 7;           // qcom,tcs-offset; qcom,tcs-config: 3 for the running state, 2 sleeping, 2 waking
constexpr uint32_t kSupplies = 3, kBuses = 5;                           // the database's kinds

struct Standing { uint32_t value; From from; };

// Whether one of our acknowledged requests keeps the chip's main supply (CX) on: a level of it, or traffic to the memory or on the system's or the
// configuration bus, which need it. Without one the last core's deepest state may really switch it off, and then no core's timer brings anybody back: only what
// is wired to the wake controller does (yzddmr6, 2026-12-10: their tablet's watchdog restarted it). Nothing here is, yet.
enum class Chip : uint8_t { Unreadable, MayGoDown, HeldUp };
constexpr uint32_t kTraffic = 1u << 29;                                 // a bus request's "valid"
inline bool holds(uint32_t kind, const uint32_t (&name)[3], const Standing &s)
{
    if (s.from != From::Ours) return false;
    if (kind == kSupplies) return name[0] == 0x6c2e7863 && name[1] == 0x6c76 && s.value;                   // "cx.lvl"
    const uint32_t two = name[0] & 0xffff;
    return (two == 0x434d || two == 0x4853 || two == 0x4e53 || two == 0x4e43) && s.value & kTraffic;       // MC, SH, SN, CN
}

// Rsc: rd(offset) from the begin of the drv's registers.
template <typename Rsc> Standing standing(uint32_t address, const QcomRpmhAsked *asked, unsigned count, const Rsc &rsc, const QcomRscLayout &l, uint32_t commands)
{
    for (unsigned i = 0; i < count; ++i)
        if (asked[i].address == address) return {asked[i].value, asked[i].acknowledged ? From::Ours : From::Unsure};
    Standing found = {0, From::Nobody};
    for (uint32_t slot = 0; slot < kRunning; ++slot)
        for (uint32_t c = 0; c < commands; ++c) {
            const uint32_t at = kSlotsAt + l.tcs_stride * slot + l.cmd_stride * c;
            if (rsc.rd(at + l.cmd_addr) == address) found = {rsc.rd(at + l.cmd_data), From::Boot};
        }
    return found;
}

// Db: rd(offset) of the command database. LINE(text): one line of the log.
template <typename Db, typename Rsc, typename Line> Chip survey(const Db &db, uint32_t bytes, const Rsc &rsc, const QcomRpmhAsked *asked, unsigned count, Line line)
{
    const uint32_t id = rsc.rd(0), config = rsc.rd(0x0c), slots = config >> 12 & 0x3f, commands = config >> 27 & 0x1f;      // drv 2's share
    if (db.rd(4) != QCOM_CMD_DB_MAGIC || !slots || slots > 16 || !commands || commands > 16) return Chip::Unreadable;
    Chip chip = Chip::MayGoDown;
    const QcomRscLayout l = qcom_rsc_layout(id);
    char text[200];
    size_t at = 0;
    const auto out = [&] { if (at) line(text), at = 0; };
    const auto half = [&](uint32_t o) { return db.rd(o & ~3u) >> (o & 2 ? 16 : 0) & 0xffff; };
    constexpr uint32_t kKinds[2] = {kBuses, kSupplies};
    constexpr From kAll[4] = {From::Ours, From::Unsure, From::Boot, From::Nobody};
    for (const uint32_t kind : kKinds)
        for (const From from : kAll) {
            for (uint32_t slave = 0; slave < 8; ++slave) {
                const uint32_t head = 8 + 16 * slave, table = 144 + half(head + 2), entries = half(head + 6);
                if (half(head) != kind) continue;
                for (uint32_t n = 0; n < entries && table + 24 * n + 24 <= bytes; ++n) {
                    const uint32_t entry = table + 24 * n, name[3] = {db.rd(entry), db.rd(entry + 4), 0}, address = db.rd(entry + 16);
                    const Standing s = standing(address, asked, count, rsc, l, commands);
                    if (s.from != from) continue;
                    if (holds(kind, name, s)) chip = Chip::HeldUp;
                    if (at > sizeof text - 28) out();
                    if (!at) at = size_t(snprintf(text, sizeof text, "%s %s:", kind == kBuses ? "buses" : "supplies", kFrom[unsigned(from)]));
                    at += size_t(from == From::Nobody ? snprintf(text + at, sizeof text - at, " %s", reinterpret_cast<const char *>(name))
                                                      : snprintf(text + at, sizeof text - at, " %s=%x", reinterpret_cast<const char *>(name), s.value));
                }
            }
            out();
        }
    at = size_t(snprintf(text, sizeof text, "the controller: version %u.%u, %u slots of %u commands", id >> 16 & 0xff, id >> 8 & 0xff, slots, commands));
    out();
    // What the controller would do by itself when the last core goes: empty unless the boot program filled it.
    for (uint32_t slot = kRunning; slot < kLast && slot < slots; ++slot) {
        const uint32_t base = kSlotsAt + l.tcs_stride * slot, enabled = rsc.rd(base + l.cmd_enable);
        at = size_t(snprintf(text, sizeof text, "slot %u for %s: commands %x", slot, slot < 5 ? "sleeping" : "waking", enabled));
        for (uint32_t c = 0; c < commands; ++c) {
            if (!(enabled >> c & 1)) continue;
            if (at > sizeof text - 28) out(), at = size_t(snprintf(text, sizeof text, "slot %u, more:", slot));
            at += size_t(snprintf(text + at, sizeof text - at, " %x=%x", rsc.rd(base + l.cmd_stride * c + l.cmd_addr), rsc.rd(base + l.cmd_stride * c + l.cmd_data)));
        }
        out();
    }
    return chip;
}

}  // namespace baldur_requests

// SPDX-License-Identifier: BSD-2-Clause-Patent
// The power controller's own two lists: what it asks for when the last core has gone, and again before the first one is back. It sends them itself, so nothing of
// ours has to run while a supply is away. Linux fills them the same way (drivers/soc/qcom/rpmh.c, rpmh_flush; rpmh-rsc.c, __tcs_buffer_write).
//
// First they carry only what already stands, with the same value in both, and one witness: the waking list asks for the memory at its high clock, which has a
// register of its own to be read from. If it runs that fast when the first core is back, the controller has sent the list; nobody else could have. (A command's own
// status said nothing in the first run, sent or not, and asked where a bus stands, the controller answers 0, always: it knows the question for voltages only.) Only
// then does the sleeping list take something away, and only what is named here: kMayGo, up to the stage that is wanted.
// Only the last core writes here, all others stopped and no request of a driver under way.
#pragma once
#include <stdint.h>
#include "QcomRpmh.h"
#include "SleepSteps.h"

namespace baldur_lists {

constexpr uint32_t kSlotsAt = 0xd00;                                    // qcom,tcs-offset
constexpr uint32_t kRunning = 3, kSleeping = 3, kWaking = 5, kEnd = 7;  // qcom,tcs-config: 3 slots for the running state, 2 sleeping, 2 waking
constexpr uint32_t kIssued = 1u << 8, kCompleted = 1u << 16;            // a command's status
constexpr uint32_t kWrite = 1u << 16 | 8, kAnswer = 1u << 8;            // CMD_MSGID_WRITE, _LEN; _RESP_REQ
constexpr uint32_t kBus = 5, kCommit = 1u << 30, kTraffic = 1u << 29;
constexpr unsigned kPerSlot = 16, kEach = 2;                            // a slot's room, and the slots of each list; the controller sends both, one after the other
constexpr unsigned kMost = kPerSlot * kEach;
// What may go while all cores stand still, from which stage of baldur-sleep-lists on; it is back before anybody needs it. Never SN4, Wi-Fi's way to the memory.
// The last stage leaves no bus and no supply's level, so the main supply (CX) goes off, and the memory refreshes itself. Whoever could still send the chip there while
// working has to rest first: see `last` below. The serial buses' QUP1 is asked for by the boot program for ever; in the running state it stays, Bluetooth hangs on it.
//
// Two ways, as in Android. What a core lives on is in the controller's two lists: the memory and the way to it. The rest the last core takes back itself in the last
// stage, in this order, each answered before the next, and gives it again in the opposite one (SleepSteps.h): a core has to be there when the supplies come.
// mmcx.lvl is the display's, and as long as it stands it asks for the main supply itself: with everything else gone the chip's own counter stayed at 0, without it the main
// supply went off for the first time (1 January 2027). The display's controller forgets everything then, so it has to have saved it (PanelDomain.h).
//
// The stage after the last takes supplies of the storage too, once its chip has said that it sleeps: the clock for both ends of its link, the PHY's supply on our side
// and that PHY's reference. Android has them off asleep. They took 8 mW (185 to 177 at the cable, 1 January 2027).
struct Going {const char *name; uint32_t stage, awake, asleep; bool byCore; uint32_t part = 0;};      // awake: if nobody's word for it is known; 0: then it is left alone
constexpr uint32_t kLast = 4, kSupplies = 5;
constexpr uint32_t kSwitch = 4;                                         // part of a supply: 0 its voltage, 4 on or off, 8 its mode
constexpr Going kMayGo[] = {
    {"LP0", 2, 0, 0, true},                                             // the sound block's: nothing plays then
    {"MM0", 3, 0, 0, true},                                             // the display's, video's and cameras' way to the memory: the boot program's word, with the panel dark
    {"CN0", 3, 0, 0, false},                                            // the way to everybody's settings: only a core goes there
    {"SN0", kLast, 0, 0, false},                                        // the system's, the boot program's word
    {"QUP1", kLast, 0, 0, true},
    {"SN2", kLast, 0x20004465, 0, true},                                // storage, USB, sound's serial block, crypto
    {"SN3", kLast, 0x2017812d, 0, true},                                // the charger's processor, the card reader. With SN2: the system network's clock stops
    {"SH1", kLast, 0x20000001, 0, false},                               // the way to the memory and the memory itself: ours (BaldurPower)
    {"SH0", kLast, 0, 0, false},
    {"MC0", kLast, 0, 0, false},
    {"QPC0", kLast, 0x20000001, 0, false},
    {"mmcx.lvl", kLast, 8, 0, false},                                   // the display's, and the memories' above it
    {"mxc.lvl", kLast, 8, 0, false},
    {"lcx.lvl", kLast, 7, 0, true},                                     // the sound block's two
    {"lmx.lvl", kLast, 7, 0, true},
    {"cx.lvl", kLast, 6, 0, true},                                      // the main supply; all of the chip's memories at the level where they keep what they have
    {"mx.lvl", kLast, 6, 1, true},
    {"xo.lvl", kLast, 3, 0, true},                                      // the crystal
    {"C8A_E0", kSupplies, 1, 0, true, kSwitch},                         // the storage's: after everything else, and the first ones back
    {"L4G_E0", kSupplies, 1, 0, true, kSwitch},
    {"L3I_E0", kSupplies, 1, 0, true, kSwitch},                         // also the cameras' and the USB 2 PHY's, which are off then
};
constexpr unsigned kGoing = sizeof kMayGo / sizeof *kMayGo;
constexpr uint32_t kStages = kSupplies;
struct Found {uint32_t address, left;};                                 // for each of kMayGo: where it is, and what the boot program asked for, 0 if nothing

// What has to be true before the last stage: nullptr, or why it is stage 3 instead.
struct Ready {bool storage, radio, cache, graphics, serial, charger, votes, display, line;};
constexpr const char *last(const Ready &r)
{
    return !r.storage ? "the storage does not rest with its domains" : !r.radio ? "the radio has its way to the memory" :
           !r.cache ? "the sound processor's part of the system cache is not reserved" :
           !r.graphics ? "the graphics block does not rest" : !r.serial ? "Bluetooth's serial line does not rest" :
           !r.charger ? "the charger's processor is awake" : !r.votes ? "the clock votes cannot be read" : !r.display ? "the display has not saved its settings" :
           !r.line ? "nothing outside of the main supply would wake the tablet" : nullptr;
}

constexpr uint32_t reach(uint32_t wanted, bool chipSleeps) { return wanted > kLast && !chipSleeps ? kLast : wanted; }      // a chip that works needs them

struct Request { uint32_t address, value; };

constexpr bool isTraffic(uint32_t address, uint32_t value) { return (address >> 16 & 7) == kBus && value & kTraffic; }

// How a request stands, as far as anybody knows: as our drivers asked, if the controller has answered; else the boot program's word; else the table's. 0: leave it alone.
inline uint32_t standsAt(const Going &going, const Found &found, const QcomRpmhAsked *asked, unsigned count)
{
    const bool bus = (found.address >> 16 & 7) == kBus;
    uint32_t value = found.left ? found.left : going.awake;
    for (unsigned i = 0; i < count; ++i) if (asked[i].address == found.address) value = asked[i].acknowledged ? asked[i].value : 0;
    return bus && !isTraffic(found.address, value) ? 0 : value;
}

// Both lists: the buses that our drivers asked for, if the controller has acknowledged them, and what kMayGo takes away up to STAGE. In the last stage some of it goes
// into STEPS instead. TAKEN: how many the sleeping list takes away.
struct Lists {Request asleep[kMost], waking[kMost]; unsigned count, taken;};
inline void compose(const QcomRpmhAsked *asked, unsigned count, const Found (&found)[kGoing], uint32_t stage, Lists &out, baldur_steps::Steps &steps)
{
    out.count = out.taken = 0;
    steps.count = steps.down = steps.silent = 0;
    const auto add = [&](uint32_t address, uint32_t asleep, uint32_t awake, bool goes) {
        if (out.count >= kMost) return;
        out.waking[out.count] = {address, awake};
        out.asleep[out.count++] = {address, asleep};
        out.taken += goes;
    };
    for (unsigned i = 0; i < count; ++i) {                              // those that stay
        if (!asked[i].acknowledged || !isTraffic(asked[i].address, asked[i].value) || !(asked[i].value & kCommit)) continue;
        bool goes = false;
        for (unsigned g = 0; g < kGoing; ++g) goes = goes || (kMayGo[g].stage <= stage && found[g].address == asked[i].address);
        if (!goes) add(asked[i].address, asked[i].value, asked[i].value, false);
    }
    for (unsigned g = 0; g < kGoing; ++g) {
        if (kMayGo[g].stage > stage || !found[g].address) continue;
        const uint32_t awake = standsAt(kMayGo[g], found[g], asked, count), commit = (found[g].address >> 16 & 7) == kBus ? kCommit : 0;
        if (!awake) continue;
        if (stage >= kLast && kMayGo[g].byCore) steps.all[steps.count++] = {found[g].address, kMayGo[g].asleep | commit, awake | commit};
        else add(found[g].address, kMayGo[g].asleep | commit, awake | commit, true);
    }
}

// For the lab: words like "SN0:0 xo.lvl:0:3", NAME:ASLEEP[:AWAKE] in hexadecimal, to see which request holds what. AWAKE is left out when it is known.
// A supply has three requests: L1D_E0 its voltage, L1D_E0+4 on or off, L1D_E0+8 its mode. With "=" for the first ":" the request is not in the lists: the last
// core takes it back itself, in the words' order (SleepSteps.h).
constexpr unsigned kTries = 20;
struct Try {char name[9]; bool given, step; uint32_t address, asleep, awake, at;};                       // address 0: there is no such request here
struct Tries {Try all[kTries]; unsigned count;};
inline const char *parse(const char *text, Tries &out)                                         // nullptr: every word was understood
{
    out.count = 0;
    const auto number = [&](uint32_t &value) {
        unsigned digits = 0;
        for (value = 0;; ++text, ++digits) {
            const char c = *text;
            const int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
            if (v < 0) return digits > 0 && digits <= 8;
            value = value << 4 | uint32_t(v);
        }
    };
    const auto wrong = [&](const char *why) { out.count = 0; return why; };
    for (;;) {
        while (*text == ' ') ++text;
        if (!*text) return nullptr;
        if (out.count == kTries) return wrong("too many words");
        Try t = {};
        unsigned n = 0;
        for (; *text && *text != ':' && *text != '=' && *text != ' ' && *text != '+'; ++text) if (n < 8) t.name[n++] = *text; else return wrong("a name has eight letters at most");
        if (n && *text == '+') {
            ++text;
            if (!number(t.at) || (t.at != 4 && t.at != 8)) return wrong("after a name come +4 or +8, a supply's switch and its mode");
        }
        t.step = *text == '=';
        if (!n || (*text != ':' && !t.step) || (++text, !number(t.asleep))) return wrong("a word is NAME:ASLEEP or NAME:ASLEEP:AWAKE, in hexadecimal");
        if (*text == ':') {
            ++text;
            if (!number(t.awake)) return wrong("a word is NAME:ASLEEP or NAME:ASLEEP:AWAKE, in hexadecimal");
            t.given = true;
        }
        if (*text && *text != ' ') return wrong("words are separated by a space");
        out.all[out.count++] = t;
    }
}
// Over what the lists and the steps have already, or out of the one into the other. A request whose value awake nobody knows is left alone: it could not be given back.
// Returns how many went in.
static_assert(kTries + kGoing <= baldur_steps::kMost);
inline unsigned apply(const Tries &tries, const QcomRpmhAsked *asked, unsigned count, Lists &out, baldur_steps::Steps &steps)
{
    unsigned in = 0;
    for (unsigned n = 0; n < tries.count; ++n) {
        const Try &t = tries.all[n];
        if (!t.address) continue;
        const uint32_t commit = (t.address >> 16 & 7) == kBus ? kCommit : 0;
        unsigned at = 0, step = 0;
        while (at < out.count && out.waking[at].address != t.address) ++at;
        while (step < steps.count && steps.all[step].address != t.address) ++step;
        uint32_t awake = t.awake;
        bool known = t.given;
        if (!known && at < out.count) known = true, awake = out.waking[at].value;
        if (!known && step < steps.count) known = true, awake = steps.all[step].awake;
        for (unsigned i = 0; !known && i < count; ++i)
            if (asked[i].address == t.address && asked[i].acknowledged) known = true, awake = asked[i].value;
        if (!known || (!t.step && at >= kMost)) continue;
        ++in;
        if (t.step) {
            steps.all[step] = {t.address, t.asleep | commit, awake | commit};
            if (step == steps.count) ++steps.count;
            if (at < out.count) --out.count, out.asleep[at] = out.asleep[out.count], out.waking[at] = out.waking[out.count];
            continue;
        }
        out.asleep[at] = {t.address, t.asleep | commit};
        out.waking[at] = {t.address, awake | commit};
        if (at == out.count) ++out.count;
        ++out.taken;
        if (step < steps.count) for (--steps.count; step < steps.count; ++step) steps.all[step] = steps.all[step + 1];      // the others keep their order
    }
    return in;
}

// The memory's clock as the witness: the base request, STANDING, asleep, and RAISED awake. It is in the lists already when its driver's request is known.
inline bool witness(uint32_t address, uint32_t standing, uint32_t raised, Lists &out)
{
    unsigned at = 0;
    while (at < out.count && out.waking[at].address != address) ++at;
    if (!address || at >= kMost) return false;
    out.asleep[at] = {address, standing};
    out.waking[at] = {address, raised};
    if (at == out.count) ++out.count;
    return true;
}
enum class Said : uint8_t { Unclear, Sent, Nothing };                   // Unclear: it ran fast before, or its clock cannot be read
constexpr uint32_t kSlow = 2600, kFast = 3000;                          // MHz: the base asks for 547, the raised word for 3187
constexpr Said said(uint32_t before, uint32_t after) { return !before || !after || before > kSlow ? Said::Unclear : after >= kFast ? Said::Sent : Said::Nothing; }

// Buses first, one clock domain after the other, and only a domain's last one commits: that is when the controller works the domain out anew. SN0 to SN5 are one,
// SH0, SH1 and SH5 another. Android's driver does the same on this chip ("SH1 20000001, SH0 60fe1082"). Each used to commit by itself here, so on the way back a
// domain was worked out up to four times while nothing else stood yet. A domain does not go on in the next slot. nullptr, or why it cannot be done.
struct Domains {uint8_t of[QCOM_RPMH_BUSES];};
inline const char *arrange(Lists &l, const Domains &domains, unsigned commands)
{
    constexpr uint32_t kSupply = 0x100;                                 // after all the buses, in the order they came
    const auto rank = [&](unsigned i) -> uint32_t {
        const uint32_t address = l.waking[i].address, number = (address & 0xffff) / 4;
        return (address >> 16 & 7) != kBus ? kSupply : number < QCOM_RPMH_BUSES ? domains.of[number] : uint32_t(QCOM_RPMH_NO_DOMAIN);
    };
    for (unsigned i = 1; i < l.count; ++i)
        for (unsigned j = i; j && rank(j - 1) > rank(j); --j) {
            const Request asleep = l.asleep[j], waking = l.waking[j];
            l.asleep[j] = l.asleep[j - 1], l.waking[j] = l.waking[j - 1];
            l.asleep[j - 1] = asleep, l.waking[j - 1] = waking;
        }
    unsigned buses = 0;
    for (; buses < l.count && rank(buses) != kSupply; ++buses) {
        const uint32_t mine = rank(buses);
        const bool last = mine == QCOM_RPMH_NO_DOMAIN || buses + 1 == l.count || rank(buses + 1) != mine;       // of a bus whose domain nobody knows: by itself
        uint32_t &asleep = l.asleep[buses].value, &waking = l.waking[buses].value;
        asleep = last ? asleep | kCommit : asleep & ~kCommit;
        waking = last ? waking | kCommit : waking & ~kCommit;
    }
    return buses > commands ? "more buses than a slot has room for" : nullptr;
}

// Rsc: rd(offset), wr(offset, value) from the begin of the drv's registers.
template <typename Rsc> bool clear(const Rsc &rsc, const QcomRscLayout &l)
{
    bool empty = true;
    for (uint32_t slot = kSleeping; slot < kEnd; ++slot) {
        const uint32_t at = kSlotsAt + l.tcs_stride * slot + l.cmd_enable;
        rsc.wr(at, 0);
        empty = empty && !rsc.rd(at);
    }
    return empty;
}

// nullptr: both lists are in place, in the controller's order. Else why not, and then both are empty, or as somebody else left them.
template <typename Rsc> const char *fill(const Rsc &rsc, Lists &lists, const Domains &domains)
{
    const unsigned count = lists.count;
    const uint32_t config = rsc.rd(0x0c), slots = config >> 12 & 0x3f, commands = config >> 27 & 0x1f;                 // drv 2's share
    if (slots < kEnd || slots > 16 || !commands || commands > kPerSlot) return "the controller has not the slots we know";
    if (!count) return "no request of ours to put there";
    if (count > commands * kEach) return "more requests than a list has room for";
    if (const char *wrong = arrange(lists, domains, commands)) return wrong;
    const QcomRscLayout l = qcom_rsc_layout(rsc.rd(0));
    for (uint32_t slot = 0; slot < kRunning; ++slot) {
        const uint32_t base = kSlotsAt + l.tcs_stride * slot;
        if (!(rsc.rd(base + l.status) & 1) || rsc.rd(base + l.cmd_enable)) return "a request is still under way";
    }
    for (uint32_t slot = kSleeping; slot < kEnd; ++slot)
        if (rsc.rd(kSlotsAt + l.tcs_stride * slot + l.cmd_enable)) return "somebody else's requests are in them";
    bool whole = true;
    for (unsigned half = 0; half < 2; ++half) {
        const Request *list = half ? lists.waking : lists.asleep;
        for (unsigned c = 0; c < count; ++c) {
            const uint32_t at = kSlotsAt + l.tcs_stride * ((half ? kWaking : kSleeping) + c / commands) + l.cmd_stride * (c % commands);
            rsc.wr(at + l.cmd_msgid, kWrite | (half ? kAnswer : 0));    // nobody is there to hear an answer when the last core has gone
            rsc.wr(at + l.cmd_addr, list[c].address);
            rsc.wr(at + l.cmd_data, list[c].value);
            whole = whole && rsc.rd(at + l.cmd_addr) == list[c].address && rsc.rd(at + l.cmd_data) == list[c].value;
        }
    }
    const auto on = [&](uint32_t first) {
        bool good = true;
        for (unsigned done = 0, slot = first; done < count; done += commands, ++slot) {
            const uint32_t at = kSlotsAt + l.tcs_stride * slot + l.cmd_enable, bits = (1u << (count - done < commands ? count - done : commands)) - 1;
            rsc.wr(at, bits);
            good = good && rsc.rd(at) == bits;
        }
        return good;
    };
    whole = whole && on(kWaking) && on(kSleeping);                      // never the list that takes away without the one that gives back
    if (whole) return nullptr;
    (void)clear(rsc, l);
    return "they do not read back as written";
}

// One bit for each command of a list, whose first slot is FIRST, that has the MARK in its status.
template <typename Rsc> uint32_t marked(const Rsc &rsc, uint32_t first, unsigned count, uint32_t mark)
{
    const QcomRscLayout l = qcom_rsc_layout(rsc.rd(0));
    const uint32_t commands = rsc.rd(0x0c) >> 27 & 0x1f;
    uint32_t bits = 0;
    for (unsigned c = 0; commands && c < count; ++c)
        bits |= uint32_t((rsc.rd(kSlotsAt + l.tcs_stride * (first + c / commands) + l.cmd_stride * (c % commands) + l.cmd_status) & mark) != 0) << c;
    return bits;
}

}  // namespace baldur_lists

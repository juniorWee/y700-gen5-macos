// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of the UCSI connector reader (BaldurTypec.h) against a model of the power firmware's UCSI block over pmic-glink. The model speaks the
// specification's own values (UCSI 1.2, Linux ucsi.h), written here as numbers, not the reader's constants: a wrong bit in the reader fails here.
//   c++ -std=c++20 -Wall -Wextra -fsanitize=address,undefined -DBALDUR_TYPEC_MODEL -I.. typec_look.cpp -o typec_look && ./typec_look
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <vector>
#include "BaldurTypec.h"
using namespace baldur_typec;
#define CHECK(x) do { if (!(x)) { std::printf("line %d: %s\n", __LINE__, #x); std::exit(1); } } while (0)

using Bytes = std::vector<uint8_t>;
constexpr uint32_t CCI_DONE = 0x80000000u, CCI_ERROR = 0x40000000u, CCI_ACK = 0x20000000u, CCI_BUSY = 0x10000000u, CCI_UNSUPPORTED = 0x02000000u;
constexpr uint32_t ST_CONNECTED = 1u << 19, ST_PROVIDER = 1u << 20, ST_USB = 1u << 21, ST_ALTMODE = 1u << 22;     // the connector status word
constexpr uint32_t partnerBits(unsigned type) {return type << 29;}

// A platform policy manager: a 48-byte (or 528-byte) block, two connectors, the rules of the specification that matter here. It notes every rule
// the reader breaks (a CONTROL write while a command is unacknowledged, a command before notifications are enabled on a PPM that insists).
struct Firmware {
    unsigned blockBytes = 48;
    uint8_t block[528] = {};
    struct Connector {bool present = false, altMode = false, charger = false, cableOnly = false;} at[2];
    bool silent = false, refusesWrites = false, notifies = true, needsEnable = false, strict = true, indicates = true;
    bool dropNextWriteAnswer = false, dropNextReadAnswer = false, busyOnce = false, errorOnce = false, shortOnce = false, neverAcks = false, refuseEnable = false;
    bool failStatus[2] = {};                                // GET_CONNECTOR_STATUS of that connector errs every time
    bool frozen[2] = {};                                    // that connector's status never changes, whatever is plugged (no indication either)
    bool lateNotices = false;                               // a notice comes one pass after the answer it belongs to (the ACK's confirming read may come first)
    bool stuckChange = false;                               // the change shown in the CCI stays shown after its ACK
    bool failNextRead = false;                              // the next READ_BUF answers with a transport error code
    uint64_t busyFor = 0;                                   // the next command is busy for that long
    uint16_t version = 0x0120;
    unsigned reads = 0, writes = 0, commands = 0, acks = 0, resets = 0, others = 0, notices = 0, violations = 0, enables = 0;
    std::vector<Bytes> controls;                            // every CONTROL written, 8 bytes each
    uint16_t notifyMask = 0;
    bool outstanding = false;                               // a command completed and not acknowledged
    uint64_t completeAt = 0;
    uint8_t pendingCommand = 0, pendingConnector = 0;
    std::deque<unsigned> changes;                           // connector changes queued; the CCI shows the first until it is acknowledged
    bool changeShown = false;
    std::deque<std::pair<uint64_t, Bytes>> late;            // answers held back on purpose, with the time they were due
    uint64_t clock = 0;

    Firmware() {put(block, version);}
    static void put(uint8_t *p, uint32_t v) {p[0] = uint8_t(v); p[1] = uint8_t(v >> 8); p[2] = uint8_t(v >> 16); p[3] = uint8_t(v >> 24);}
    static uint32_t get(const uint8_t *p) {return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;}
    uint32_t cci() const {return get(block + 4);}
    void setCci(uint32_t v) {put(block + 4, v);}
    uint32_t shownChange() const {return changeShown && !changes.empty() ? (changes.front() << 1) : 0u;}

    Bytes header(uint32_t opcode, unsigned bytes)
    {
        Bytes r(bytes, 0);
        put(r.data(), 32779); put(r.data() + 4, 0); put(r.data() + 8, opcode);
        return r;
    }
    void notice(std::vector<Bytes> &out)
    {
        if (!notifies) return;
        ++notices;
        if (lateNotices) late.push_back({clock, header(0x13, 24)});
        else out.push_back(header(0x13, 24));
    }
    void showNextChange()
    {
        if (!changes.empty() && !changeShown) {
            changeShown = true;
            setCci((cci() & ~0xfeu) | (changes.front() << 1));
        }
    }
    // A message from the reader; the answers, if any, go to out (several are possible: an answer and a notice).
    void take(const uint8_t *m, uint32_t bytes, uint64_t now, std::vector<Bytes> &out)
    {
        clock = now;
        CHECK(bytes == 12 || bytes == 12 + blockBytes + 4);
        CHECK(get(m) == 32779 && get(m + 4) == 1);
        const uint32_t opcode = get(m + 8);
        if (silent) return;
        if (opcode == 0x11) {
            ++reads;
            Bytes r = header(0x11, 12 + blockBytes + 4);
            memcpy(r.data() + 12, block, blockBytes);
            if (failNextRead) {failNextRead = false; put(r.data() + 12 + blockBytes, 5);}
            if (dropNextReadAnswer) dropNextReadAnswer = false;
            else out.push_back(r);
            return;
        }
        CHECK(opcode == 0x12);
        ++writes;
        Bytes r = header(0x12, 16);
        put(r.data() + 12, refusesWrites ? 7u : 0u);
        if (dropNextWriteAnswer) dropNextWriteAnswer = false;
        else out.push_back(r);
        if (refusesWrites) return;
        const uint8_t *control = m + 12 + 8;
        controls.push_back(Bytes(control, control + 8));
        memcpy(block + 8, control, 8);
        if (control[0] == 0x04) {                           // ACK_CC_CI
            ++acks;
            if (!outstanding && (control[2] & 2) && strict) ++violations;      // nothing to acknowledge
            uint32_t c = cci();
            if (control[2] & 2) {c &= ~(CCI_DONE | CCI_ERROR | CCI_UNSUPPORTED | 0xff00u); outstanding = false;}
            if (control[2] & 1) {
                if (!changeShown && strict) ++violations;
                if (changeShown && !stuckChange) {changes.pop_front(); changeShown = false; c &= ~0xfeu;}
            }
            if (!neverAcks) c |= CCI_ACK;
            setCci(c);
            showNextChange();
            notice(out);
            return;
        }
        if (outstanding || pendingCommand) ++violations;    // a command on top of one not yet acknowledged
        if (needsEnable && control[0] != 0x05 && control[0] != 0x01) return;    // a PPM that ignores everything before SET_NOTIFICATION_ENABLE
        ++commands;
        if (control[0] == 0x01) ++resets;
        else if (control[0] != 0x12 && control[0] != 0x05) ++others;
        if (control[0] == 0x05) {notifyMask = uint16_t(control[2] | control[3] << 8); ++enables; needsEnable = false;}
        pendingCommand = control[0];
        pendingConnector = control[2];
        completeAt = now + (busyFor ? busyFor : busyOnce ? 400 : 20);
        setCci((cci() & (0xfeu | CCI_ACK)) | (busyOnce || busyFor ? CCI_BUSY : 0));
        busyOnce = false;
        busyFor = 0;
    }
    uint32_t statusWord(unsigned k) const
    {
        const Connector &c = at[k];
        uint32_t w = 0;
        if (c.present || c.cableOnly) w |= ST_CONNECTED;
        if (c.present && !c.charger) w |= ST_PROVIDER;
        if (c.present) w |= ST_USB | (c.altMode ? ST_ALTMODE : 0);
        w |= partnerBits(c.cableOnly ? 3 : c.charger ? 1 : c.present ? 2 : 0);
        return w;
    }
    void tick(uint64_t now, std::vector<Bytes> &out)
    {
        clock = now;
        while (!late.empty() && late.front().first < now) {out.push_back(late.front().second); late.pop_front();}     // a pass later than due
        if (!pendingCommand || now < completeAt) return;
        uint32_t c = cci() & (0xfeu | CCI_ACK);
        c &= ~CCI_ACK;
        if (pendingCommand == 0x12) {
            memset(block + 16, 0, 16);
            if (errorOnce || (pendingConnector >= 1 && pendingConnector <= 2 && failStatus[pendingConnector - 1])) {errorOnce = false; c |= CCI_ERROR;}
            else if (shortOnce) {shortOnce = false; c |= CCI_DONE | 2u << 8;}
            else {put(block + 16, statusWord(pendingConnector - 1)); c |= CCI_DONE | 9u << 8;}
        } else {
            c |= pendingCommand == 0x05 && refuseEnable ? CCI_ERROR : CCI_DONE;
        }
        setCci(c);
        outstanding = true;
        pendingCommand = 0;
        notice(out);
    }
    // A plug comes or goes: the change is queued; the CCI shows it when no other is shown; a notice goes out when connect changes are enabled.
    void plug(unsigned k, bool present, bool altMode, bool charger, std::vector<Bytes> &out)
    {
        if (frozen[k]) return;
        at[k].present = present;
        at[k].altMode = altMode;
        at[k].charger = charger;
        if (!indicates) return;                             // the firmware of log 164: the status changes, nothing else does
        changes.push_back(k + 1);
        showNextChange();
        if (notifyMask & (1u << 14)) notice(out);
    }
};

struct Run {
    Reader reader = {};
    Firmware fw;
    uint64_t now = 50000;
    std::vector<Report> reports;
    unsigned sends = 0;
    bool noRoom = false;
    static void told(void *context, const Report &r) {static_cast<Run *>(context)->reports.push_back(r);}
    Run()
    {
        reader.enabled = true;
        reader.report = told;
        reader.context = this;
        reader.state(true, now);
    }
    // One pass of the link thread's loop: step, send what is wanted, receive the answers.
    void pass()
    {
        std::vector<Bytes> out;
        reader.step(now);
        uint8_t m[kMessage];
        uint32_t bytes = 0;
        if (reader.next(m, &bytes)) {
            if (noRoom) reader.sent(false, now);
            else {
                ++sends;
                fw.take(m, bytes, now, out);
                reader.sent(true, now);
            }
        }
        fw.tick(now, out);
        for (auto &r : out) reader.receive(r.data(), uint32_t(r.size()), now);
    }
    void run(uint64_t ms, uint64_t stepMs = 10) {for (const uint64_t until = now + ms; now < until; now += stepMs) pass();}
    void plug(unsigned k, bool present, bool altMode = false, bool charger = false)
    {
        std::vector<Bytes> out;
        fw.plug(k, present, altMode, charger, out);
        for (auto &m : out) reader.receive(m.data(), uint32_t(m.size()), now);
    }
    uint64_t untilReports(size_t n, uint64_t most)          // the time to the n-th report; then a moment more, for the report's ACK to go
    {
        const uint64_t from = now;
        while (reports.size() < n && now - from < most) run(10);
        const uint64_t took = now - from;
        run(300);
        return took;
    }
    const Report *last(unsigned c) const                    // the last report about connector c
    {
        for (size_t i = reports.size(); i-- > 0;) if (reports[i].connector == c) return &reports[i];
        return nullptr;
    }
    bool says(unsigned c, bool present) const {const Report *r = last(c); return r && r->known && r->present == present;}
    uint64_t untilSays(unsigned c, bool present, uint64_t most)     // the time until the last report about c says so; then a moment for its ACK
    {
        const uint64_t from = now;
        while (!says(c, present) && now - from < most) run(10);
        const uint64_t took = now - from;
        run(400);
        return took;
    }
    size_t count(unsigned c) const {size_t n = 0; for (auto &r : reports) n += r.connector == c; return n;}
    bool control(size_t i, uint8_t c0, uint8_t c2, uint8_t c3 = 0) const
    {
        return i < fw.controls.size() && fw.controls[i][0] == c0 && fw.controls[i][1] == 0 && fw.controls[i][2] == c2 && fw.controls[i][3] == c3;
    }
    void start()
    {
        run(7000);
        CHECK(reader.phase == Reader::Idle);
    }
};

int main()
{
    {   // The start: nothing before 3 s; then notifications first, both connectors, every command acknowledged; the exact CONTROL bytes.
        Run r;
        r.fw.at[0].present = r.fw.at[0].altMode = true;
        r.run(2900);
        CHECK(r.sends == 0 && r.fw.reads == 0);
        r.start();
        CHECK(r.fw.resets == 0 && r.fw.others == 0 && r.fw.violations == 0);
        CHECK(r.fw.notifyMask == 0xc801);
        CHECK(r.fw.controls.size() == 6);
        CHECK(r.control(0, 0x05, 0x01, 0xc8) && r.control(1, 0x04, 0x02) && r.control(2, 0x12, 0x01) && r.control(3, 0x04, 0x02) && r.control(4, 0x12, 0x02) && r.control(5, 0x04, 0x02));
        CHECK(r.reports.size() == 2 && r.reader.rounds == 1 && r.reader.trust == 0);
        CHECK(r.reports[0].connector == 0 && r.reports[0].known && r.reports[0].present && r.reports[0].monitor && !r.reports[0].trusted);
        CHECK(r.reports[1].connector == 1 && r.reports[1].known && !r.reports[1].present && !r.reports[1].trusted);   // a weak nothing: no change seen yet
        CHECK(!r.reader.busy());
        const unsigned reads = r.fw.reads;
        r.run(r.reader.readAt + Reader::kIdlePoll - 500 - r.now);
        CHECK(r.fw.reads == reads);                             // idle: nothing until the poll
        r.run(1500);
        CHECK(r.reader.rounds == 2 && r.reports.size() == 4 && r.fw.violations == 0);     // the poll: a round, both connectors told again
        CHECK(!r.reports[3].trusted);
        // A keyboard at the side: reported within the moment, in a round over both connectors, the change acknowledged with its status (04 00 03).
        const size_t n = r.fw.controls.size();
        r.plug(1, true);
        CHECK(r.untilSays(1, true, 2000) < 600);
        CHECK(r.last(1)->present && !r.last(1)->monitor && r.last(1)->provider && r.last(1)->trusted);
        CHECK(r.control(n, 0x12, 0x01) && r.control(n + 1, 0x04, 0x02) && r.control(n + 2, 0x12, 0x02) && r.control(n + 3, 0x04, 0x03));
        CHECK(r.fw.changes.empty() && (r.fw.cci() & 0xfe) == 0 && r.fw.violations == 0);
        CHECK(r.reader.trust == 2);                             // the side showed a change; the bottom has not yet
        r.run(2000);
        CHECK(!r.last(0)->trusted && r.last(0)->present && r.last(0)->monitor);    // the bottom's monitor, told again in the same round: its own changes not yet seen
        // Pulled.
        r.plug(1, false);
        CHECK(r.untilSays(1, false, 2000) < 600 && r.last(1)->trusted);
        // A charger at the bottom instead of the monitor: the bottom's change makes the bottom trusted too.
        r.plug(0, false);
        r.untilSays(0, false, 2000);
        r.plug(0, true, false, true);
        CHECK(r.untilSays(0, true, 2000) < 600);
        CHECK(r.last(0)->present && !r.last(0)->monitor && !r.last(0)->provider && r.last(0)->partner == 1 && r.last(0)->trusted);
        CHECK(r.reader.trust == 3 && r.fw.resets == 0 && r.fw.others == 0 && r.fw.violations == 0);
        // The channel goes: both connectors withdrawn; it comes back: the start again, both reported again, trusted no more (the firmware may
        // have started afresh: what it showed before is no evidence now).
        const size_t before = r.reports.size();
        r.reader.state(false, r.now);
        CHECK(r.reports.size() == before + 2 && !r.reports[before].known && !r.reports[before + 1].known);
        r.run(1000);
        CHECK(r.fw.reads + r.fw.writes == r.sends);
        r.reader.state(true, r.now);
        r.start();
        CHECK(r.reports.size() == before + 4 && r.reports[before + 2].known && r.reports[before + 3].known && !r.reports[before + 3].trusted);
        CHECK(r.reader.trust == 0 && !r.reports[before + 2].trusted);
    }
    {   // A PPM that ignores every command before SET_NOTIFICATION_ENABLE: the start works all the same.
        Run r;
        r.fw.needsEnable = true;
        r.start();
        CHECK(r.reports.size() == 2 && r.fw.violations == 0 && r.fw.enables == 1);
    }
    {   // Two changes close together: the second shows up with the ACK of the first and is served at once, not by the 10 s poll.
        Run r;
        r.start();
        r.plug(0, true);                                        // its notice goes out
        r.fw.notifies = false;                                  // no notice for the second: the CCI after the first's ACK must carry it
        r.plug(1, true);
        CHECK(r.untilSays(0, true, 3000) < 1500 && r.untilSays(1, true, 3000) < 1500);
        r.run(1500);
        CHECK(r.fw.changes.empty() && r.fw.violations == 0 && r.reader.phase == Reader::Idle);
    }
    {   // No notices from the firmware at all: the change is found by the poll.
        Run r;
        r.fw.notifies = false;
        r.start();
        CHECK(r.reports.size() == 2);
        r.plug(1, true);
        CHECK(r.untilSays(1, true, Reader::kIdlePoll + 2000) <= Reader::kIdlePoll + 1500 && r.last(1)->trusted);
    }
    {   // The firmware of log 164: no notice, no change in the CCI, ever; only the status word changes. The round every 10 s finds the plug;
        // until then nothing is trusted, from then on it is.
        Run r;
        r.fw.notifies = false;
        r.fw.indicates = false;
        r.start();
        CHECK(r.reports.size() == 2 && !r.reports[0].trusted && !r.reports[1].trusted && r.reader.trust == 0);
        r.run(25000);
        CHECK(r.reader.rounds == 3 && r.reader.trust == 0 && r.count(1) == 3 && !r.last(1)->trusted);    // two polls, both told each time, still weak
        CHECK(r.reader.quietRounds == 0 && r.reader.heldRounds == 0);                                       // the poll's rounds are never held back
        r.plug(1, true);
        CHECK(r.untilSays(1, true, Reader::kIdlePoll + 2000) <= Reader::kIdlePoll + 1500);
        CHECK(r.reader.trust == 2 && r.last(1)->trusted);
        r.run(12000);
        CHECK(!r.last(0)->trusted && !r.last(0)->present);     // the bottom's nothing is still weak: that connector has shown nothing
        CHECK(r.fw.violations == 0 && r.reader.phase == Reader::Idle);
        r.plug(1, false);
        CHECK(r.untilSays(1, false, Reader::kIdlePoll + 2000) <= Reader::kIdlePoll + 1500 && r.last(1)->trusted);
    }
    {   // A status that errs once: the round is done again; the plug is reported.
        Run r;
        r.start();
        r.fw.errorOnce = true;
        r.plug(1, true);
        CHECK(r.untilSays(1, true, 3000) < 1500);
        r.run(1500);
        CHECK(r.fw.violations == 0 && r.fw.changes.empty() && r.reader.phase == Reader::Idle);
        // A status too short, once: the same.
        r.fw.shortOnce = true;
        r.plug(1, false);
        CHECK(r.untilSays(1, false, 3000) < 1500);
        r.run(1500);
        CHECK(r.fw.violations == 0 && r.reader.phase == Reader::Idle);
    }
    {   // A powered cable alone is not a plug; the status says so.
        Run r;
        r.fw.at[0].cableOnly = true;
        r.start();
        CHECK(r.reports.size() == 2 && !r.reports[0].present);
    }
    {   // The firmware is silent: given up after three lost messages, nothing more is sent, and a channel that comes back changes nothing.
        Run r;
        r.fw.silent = true;
        r.run(20000);
        CHECK(r.reader.phase == Reader::Failed && r.reader.gaveUp);
        CHECK(r.reader.lost == Reader::kGiveUp);
        const unsigned sends = r.sends;
        r.run(60000);
        CHECK(r.sends == sends && r.reports.empty());
        r.reader.state(false, r.now);
        r.reader.state(true, r.now);
        r.fw.silent = false;
        r.run(20000);
        CHECK(r.sends == sends && r.reader.phase == Reader::Failed);
    }
    {   // No UCSI (version 0): given up at once, for the boot.
        Run r;
        r.fw.block[0] = r.fw.block[1] = 0;
        r.run(5000);
        CHECK(r.reader.phase == Reader::Failed && r.fw.writes == 0 && r.reader.gaveUp);
    }
    {   // The firmware refuses the writes: given up, nothing reported.
        Run r;
        r.fw.refusesWrites = true;
        r.run(20000);
        CHECK(r.reader.phase == Reader::Failed && r.reports.empty());
        CHECK(r.fw.writes == Reader::kGiveUp);
    }
    {   // The notification enable is refused: acknowledged, then given up for the boot.
        Run r;
        r.fw.refuseEnable = true;
        r.run(6000);
        CHECK(r.reader.phase == Reader::Failed && r.reader.gaveUp && r.reports.empty());
        CHECK(r.fw.controls.size() == 2 && r.control(0, 0x05, 0x01, 0xc8) && r.control(1, 0x04, 0x02) && r.fw.violations == 0);
        const unsigned sends = r.sends;
        r.run(20000);
        CHECK(r.sends == sends);
    }
    {   // The boot loader left a command complete and a change unacknowledged: acknowledged first, then notifications, then the survey.
        Run r;
        r.fw.setCci(CCI_DONE | (1u << 1));
        r.fw.changes.push_back(1);
        r.fw.changeShown = true;
        r.fw.outstanding = true;
        r.start();
        CHECK(r.reports.size() == 2 && r.fw.violations == 0);
        CHECK(r.control(0, 0x04, 0x03) && r.control(1, 0x05, 0x01, 0xc8));
        CHECK(r.reader.trust == 0 && !r.reports[0].trusted);   // the boot loader's leftover is no evidence of anything
        // Nor is a connector this tablet has not.
        Run q;
        q.fw.setCci(3u << 1);
        q.fw.changes.push_back(3);
        q.fw.changeShown = true;
        q.start();
        CHECK(q.reports.size() == 2 && q.reader.trust == 0 && q.reader.oddChanges == 1);
    }
    {   // The boot loader left the PPM busy: no CONTROL write while it is, the start goes on when it clears.
        Run r;
        r.fw.setCci(CCI_BUSY);
        r.run(3500);
        CHECK(r.fw.writes == 0 && r.reader.phase == Reader::Clearing);
        r.fw.setCci(0);
        r.start();
        CHECK(r.reports.size() == 2 && r.fw.violations == 0);
    }
    {   // Busy for a while on the first command: waited for, not retried.
        Run r;
        r.fw.busyOnce = true;
        r.start();
        CHECK(r.reports.size() == 2 && r.fw.commands == 3 && r.fw.violations == 0);
    }
    {   // The answer to a write is lost after the PPM took the command: no second write; the CCI tells.
        Run r;
        r.start();
        r.fw.dropNextWriteAnswer = true;
        r.plug(1, true);
        CHECK(r.untilSays(1, true, 4000) < 3000);
        r.run(1500);
        CHECK(r.fw.violations == 0 && r.reader.lost == 1 && r.reader.phase == Reader::Idle);
        // The answer to a CCI read is lost: read again, no new write.
        r.fw.dropNextReadAnswer = true;
        r.plug(1, false);
        CHECK(r.untilSays(1, false, 4000) < 3000);
        r.run(1500);
        CHECK(r.fw.violations == 0 && r.reader.phase == Reader::Idle);
    }
    {   // The ACK is never confirmed: a failure each, bounded, the reader goes on; three in a row and it gives up (a round has two).
        Run r;
        r.start();
        r.fw.neverAcks = true;
        r.fw.strict = false;
        r.plug(1, true);
        r.run(6000);
        CHECK(r.says(1, true) && r.reader.failures == 2 && r.reader.phase == Reader::Idle);
        r.plug(1, false);
        r.run(6000);
        CHECK(r.reader.phase == Reader::Failed);
    }
    {   // Failures with successes between them do not add up.
        Run r;
        r.start();
        for (int i = 0; i < 5; ++i) {
            r.fw.errorOnce = true;
            r.plug(1, i % 2 == 0);
            r.run(3000);
            CHECK(r.says(1, i % 2 == 0));
        }
        CHECK(r.reader.phase == Reader::Idle);
    }
    {   // No room on the channel: the message waits, the quick pace is given up after half a second, after 3 s it counts as a failure; the
        // command's time runs from the moment it went.
        Run r;
        r.noRoom = true;
        r.run(3100);
        CHECK(r.sends == 0 && r.reader.wanted && r.reader.busy());
        r.run(600);
        CHECK(!r.reader.busy() && r.reader.wanted);
        r.run(2500);
        CHECK(r.reader.failures == 1 && r.reader.phase == Reader::Clearing);
        r.noRoom = false;
        r.start();
        CHECK(r.reports.size() == 2);
        r.noRoom = true;
        r.plug(1, true);
        r.run(2800);                                            // the status is composed, nothing goes
        r.noRoom = false;
        CHECK(r.untilSays(1, true, 4000) < 1500);
        r.run(1500);
        CHECK(r.reader.phase == Reader::Idle && r.fw.violations == 0);
    }
    {   // UCSI 2.x: a 528-byte block; the writes are sized to it.
        Run r;
        r.fw.blockBytes = 528;
        r.fw.version = 0x0200;
        Firmware::put(r.fw.block, 0x0200);
        r.start();
        CHECK(r.reports.size() == 2 && r.reader.block == 528 && r.fw.violations == 0);
    }
    {   // The status of one connector errs every time: a retry at once, then only the poll's rounds; its report is withdrawn after three; the
        // other connector goes on being reported; nothing keeps the channel busy.
        Run r;
        r.fw.at[1].present = true;
        r.start();
        r.fw.failStatus[1] = true;
        r.run(60000);
        const unsigned rounds = r.reader.rounds;
        CHECK(rounds >= 6 && rounds <= 9);                      // the start, one retry, then six polls at most
        CHECK(r.reader.phase == Reader::Idle && r.fw.violations == 0);
        const Report *side = r.last(1);
        CHECK(side && !side->known && r.reader.statusErrors[1] >= 3);     // withdrawn
        r.plug(0, true);
        CHECK(r.untilSays(0, true, Reader::kIdlePoll + 2000) <= Reader::kIdlePoll + 1500);     // the bottom still comes
        r.fw.failStatus[1] = false;
        CHECK(r.untilSays(1, true, Reader::kIdlePoll + 2000) <= Reader::kIdlePoll + 1500);     // and the side, once its status answers again
    }
    {   // The firmware's notice for each ACK comes after the read that confirmed the ACK: a notice without a change starts a round twice, then
        // rounds come with the poll only; a plug's change lets them through again.
        Run r;
        r.fw.lateNotices = true;
        r.start();
        r.run(40000);
        CHECK(r.reader.rounds <= 1 + 2 + 4 && r.reader.heldRounds > 0 && r.reader.phase == Reader::Idle && r.fw.violations == 0);
        r.plug(1, true);
        CHECK(r.untilSays(1, true, 2000) < 1500);               // the change's round went through
        const unsigned rounds = r.reader.rounds;
        r.run(30000);
        CHECK(r.reader.rounds <= rounds + 2 + 3 && r.reader.phase == Reader::Idle && r.fw.violations == 0);     // two by notices, then the poll's
    }
    {   // The change shown in the CCI stays shown after its ACK: served, then served once more, then left to the poll.
        Run r;
        r.start();
        r.fw.stuckChange = true;
        r.plug(1, true);
        CHECK(r.untilSays(1, true, 2000) < 1500);
        r.run(30000);
        CHECK(r.reader.rounds <= 1 + 3 + 3 && r.reader.heldRounds > 0 && r.reader.phase == Reader::Idle);
    }
    {   // Two changes on the same connector: the second shows up with the ACK of the first and is served at once, not by the 10 s poll.
        Run r;
        r.start();
        r.plug(1, true);
        const size_t n = r.fw.controls.size();
        while (!(r.fw.controls.size() > n + 2 && r.fw.controls[n + 2][0] == 0x12 && r.fw.controls[n + 2][2] == 2 && r.fw.outstanding)) r.pass(), r.now += 10;
        r.fw.notifies = false;
        r.plug(1, false);                                       // queued while the first change's status waits for its ACK
        CHECK(r.untilSays(1, false, 3000) < 1500 && r.fw.violations == 0 && r.fw.changes.empty());
    }
    {   // A READ_BUF fails after the command was taken: the read is done again, the command never (it may well have gone through).
        Run r;
        r.start();
        const unsigned commands = r.fw.commands;
        r.fw.failNextRead = true;
        r.plug(1, true);
        CHECK(r.untilSays(1, true, 4000) < 3000);
        r.run(1500);
        CHECK(r.fw.violations == 0 && r.fw.commands == commands + 2 && r.reader.phase == Reader::Idle && r.reader.failures == 0);
    }
    {   // A command busy for longer than its time: waited for, no second CONTROL write over it; given up when it never ends.
        Run r;
        r.start();
        r.fw.busyFor = 4500;
        r.plug(1, true);
        CHECK(r.untilSays(1, true, 8000) < 6000);
        r.run(1500);
        CHECK(r.fw.violations == 0 && r.reader.failures <= 1 && r.reader.phase == Reader::Idle);
        r.fw.busyFor = 60000;
        r.plug(1, false);
        r.run(12000);
        CHECK(r.reader.phase == Reader::Failed && r.fw.violations == 0);
    }
    {   // The bottom connector works, the side's status is dead: the side is never trusted, its "nothing" stays weak.
        Run r;
        r.fw.frozen[1] = true;
        r.start();
        r.plug(0, true);
        CHECK(r.untilSays(0, true, 2000) < 1500 && r.last(0)->trusted);
        r.plug(1, true);                                        // nothing happens in the firmware
        r.run(25000);
        CHECK(r.reader.trust == 1 && !r.last(1)->trusted && !r.last(1)->present && r.reader.phase == Reader::Idle);
    }
    {   // The firmware starts afresh while the channel is down: the connect status the reader remembers is no evidence afterwards.
        Run r;
        r.fw.at[1].present = true;
        r.start();
        r.plug(1, false);
        CHECK(r.untilSays(1, false, 2000) < 1500 && r.reader.trust == 2);
        r.reader.state(false, r.now);
        r.fw.at[1].present = true;                              // a plug while the channel was down: the words differ from the last ones read
        r.reader.state(true, r.now);
        r.start();
        CHECK(r.reader.trust == 0 && r.last(1)->present && !r.last(1)->trusted);
    }
    {   // What the USB driver is told, for every kind of report.
        Report r = {};
        CHECK(usbPresent(r) == -1);
        r.known = true;
        CHECK(usbPresent(r) == -1);                             // a weak nothing
        r.trusted = true;
        CHECK(usbPresent(r) == 0);
        r.present = true;
        CHECK(usbPresent(r) == 1);
        r.trusted = false;
        CHECK(usbPresent(r) == 1);
    }
    {   // Off: nothing at all.
        Run r;
        r.reader.enabled = false;
        r.reader.state(true, r.now);
        r.run(20000);
        CHECK(r.sends == 0 && r.reader.phase == Reader::Off);
    }
    {   // The exact bytes of a read and of a write.
        Run r;
        r.noRoom = true;
        r.run(3100);
        uint8_t m[kMessage];
        uint32_t bytes = 0;
        CHECK(r.reader.next(m, &bytes) && bytes == 12);
        CHECK(Reader::word(m) == 32779 && Reader::word(m + 4) == 1 && Reader::word(m + 8) == 0x11);
        r.noRoom = false;
        r.pass();                                               // the read goes and is answered: the first command is composed
        CHECK(r.sends == 1 && r.reader.next(m, &bytes) && bytes == 64);
        CHECK(Reader::word(m + 8) == 0x12 && m[12 + 8] == 0x05 && m[12 + 8 + 2] == 0x01 && m[12 + 8 + 3] == 0xc8);
        for (unsigned i = 12; i < 12 + 8; ++i) CHECK(m[i] == 0);
        for (unsigned i = 12 + 16; i < 64; ++i) CHECK(m[i] == 0);
    }
    std::printf("all passed\n");
    return 0;
}

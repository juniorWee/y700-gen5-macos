// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// What is plugged into the two USB-C connectors, asked of the power firmware through UCSI (owner 32779 on the battery driver's GLINK channel).
// Message layout: Linux's ucsi_glink.c (facts only); the data structure, the commands and the order: the USB Type-C Connector System Software
// Interface specification 1.2 and Linux's ucsi.c, as UniXNU-iceland's hakios_iceland_ucsi.h follows them. Three commands are used, none of which
// changes a power role, a data role or a contract: SET_NOTIFICATION_ENABLE (command complete, error, connect and partner changes; once, first,
// since a PPM may ignore everything else before it), GET_CONNECTOR_STATUS (both connectors, in a round: at the start, after a connector change
// the CCI shows, after a notice that shows none as long as such rounds find something, and every 10 s in any case, since the firmware of
// log 164 raised neither a notice nor a change for a plug) and ACK_CC_CI after each of them. The firmware's policy manager is never reset. On
// with baldur-typec=1 only.
//
// Everything runs on the link thread (BaldurBattery.cpp): receive() gets this owner's messages, step() moves on, next() hands over the one message
// that may be on the way, sent() hears whether it went. What a connector holds goes to the callback (the USB driver's baldur_usb_plug) and, when
// it changes, to the log; every round logs both connectors' raw status words and what started it. A connector's "nothing" is marked trusted
// only once the firmware has shown that it reports that connector's changes (a connector change in the CCI answered by its status, or a
// connect status that differs from the last one read; what the boot loader left in the CCI does not count, nor anything from before the
// channel last went): until then the USB driver takes such a connector as unknown and looks at it as it did without UCSI. When the channel
// goes or the reader gives up, the callback hears that the connectors are unknown again; so it does for one connector whose status fails three
// times in a row. Three transport failures in a row (a lost message, a refused write, a command that errs or does not complete) and it gives
// up for the boot. Rounds that nothing starts but a notice or a change the CCI shows, and that find no change, stop after two until the poll
// finds one: a firmware that notifies every completion, or leaves a change shown, cannot keep the channel busy. tests/typec_look.cpp stands in
// for the firmware with the specification's own bit values.
#include <stdint.h>
#include <string.h>

#ifdef BALDUR_TYPEC_MODEL
#include <stdio.h>
#define typec_log(format, ...) printf("  | typec: " format "\n", ##__VA_ARGS__)
#else
#include <IOKit/IOLib.h>                                    // IOLog and snprintf
#define typec_log(format, ...) IOLog("BALDUR Platform: typec: " format "\n", ##__VA_ARGS__)
#endif

namespace baldur_typec {

constexpr uint32_t kOwner = 32779, kRequest = 1, kReadBuf = 0x11, kWriteBuf = 0x12, kNotice = 0x13;
constexpr unsigned kBlock = 48, kBlock2 = 528;             // the UCSI data structure (1.x; 2.x): version at 0, CCI at 4, control at 8, message in at 16
constexpr unsigned kMessage = 12 + kBlock2 + 4;             // the longest message either way
constexpr unsigned kConnectors = 2;                         // 1 the bottom connector, 2 the side one (UCSI counts from 1)
constexpr uint8_t kAck = 0x04, kSetNotify = 0x05, kGetStatus = 0x12;
constexpr uint32_t kCciChange = 0xfe, kCciLength = 0xff00, kCciNotSupported = 1u << 25, kCciBusy = 1u << 28, kCciAcked = 1u << 29,
                   kCciError = 1u << 30, kCciDone = 1u << 31;
constexpr uint32_t kStatusConnected = 1u << 19;             // the connector status's first word
constexpr uint16_t kNotifyMask = 1u | 1u << 11 | 1u << 14 | 1u << 15;  // command completed, connector partner change, connect change, error
constexpr uint8_t kAckChange = 1, kAckCommand = 2;
constexpr uint8_t kPartnerCable = 3;                        // a powered cable with nothing at its end

struct Report {
    unsigned connector;         // 0 bottom, 1 side
    bool known;                 // false: the reader withdraws what it said about this connector (the channel went, it gave up, the status fails)
    bool trusted;               // the firmware has shown that it reports this connector's changes; a "nothing" before that is weak
    bool present, monitor;      // monitor: the partner is in an alternate mode (the status does not say which; on this tablet the firmware does DisplayPort only)
    bool provider;              // this tablet gives the power
    uint8_t partner;            // UCSI's partner type: 1 a host or a charger, 2 a device, 4 a device behind a powered cable, 5 debug, 6 audio
};

inline const char *connectorName(unsigned c) {return c == 0 ? "bottom" : c == 1 ? "side" : "?";}
// What the USB driver is told (baldur_usb_plug's present): a plug, nothing, or unknown (-1) for a withdrawal and for a "nothing" not yet trusted.
inline int usbPresent(const Report &r) {return !r.known ? -1 : r.present ? 1 : r.trusted ? 0 : -1;}

struct Reader {
    enum Phase : uint8_t {Off, Waiting, Clearing, Enabling, Surveying, Idle, Failed};
    enum Stage : uint8_t {Free, Writing, Acking};           // of the command under way: written and awaiting its completion; its ACK written
    enum Flight : uint8_t {None, Read, Write};              // the message on the way
    enum Started : uint8_t {NoRound, ByStart, ByPoll, ByNotice, ByChange, ByRetry};     // what started a round
    static constexpr uint64_t kStartDelay = 3000, kAnswerMs = 1500, kCompleteMs = 3000, kSendMs = 3000, kPoll = 150, kIdlePoll = 10000;
    static constexpr unsigned kGiveUp = 3, kErrorsMost = 3, kQuietMost = 2;

    void (*report)(void *context, const Report &r);
    void *context;
    bool enabled, up, gaveUp;                               // gaveUp: for the boot, whatever the channel does
    Phase phase;
    Stage stage;
    Flight flight;
    bool wanted, noticed, acked, clearing, fatal, lastOk, roundChange;
    uint8_t pending, rounding, readWhy;                     // Started: the round to run; the round under way; why the idle read went (ByPoll, ByNotice)
    uint8_t roundFor, pendingFor, stuckConnector;           // the connector (from 1) whose change started the round under way, the pending one; one whose change stays shown
    uint8_t command[8], ackBits, connector, surveyed, fresh;
    uint8_t trust;                                          // bit per connector: the firmware has shown that it reports its changes
    uint8_t outgoing[kMessage];
    uint32_t outgoingBytes, block;                          // block: the data structure's size as the firmware's answers show it
    uint64_t now, startAt, sentAt, wantedSince, commandAt, readAt, polledAt, clearingSince;
    unsigned failures, lost, errors, notices, idleNotices, reads, writes, rounds, changes, quietRounds, heldRounds, oddChanges;
    unsigned statusErrors[kConnectors], errorsFor[kConnectors], changesFor[kConnectors];
    uint16_t version;
    uint32_t cci, roundCci;                                 // the CCI as last read; as read before the round under way
    uint32_t words[kConnectors][2];                         // each connector's status, its first two words, as last read
    uint8_t data[kBlock];                                   // the first 48 bytes of the structure: all this reader looks at
    uint8_t known;                                          // bit per connector: reported at least once
    bool present[kConnectors], monitor[kConnectors], told[kConnectors];

    bool working() const {return phase == Clearing || phase == Enabling || phase == Surveying || (phase == Idle && (stage != Free || pending || rounding || noticed));}
    bool busy() const {return enabled && up && working() && !(wanted && now - wantedSince > 500);}    // the link thread's quick pace, not while a send waits long

    void state(bool isUp, uint64_t ms)
    {
        up = isUp;
        now = ms;
        flight = None;
        wanted = noticed = clearing = fatal = false;
        pending = rounding = NoRound;
        pendingFor = roundFor = 0;
        stage = Free;
        surveyed = 0;
        if (!enabled) {
            phase = Off;
            return;
        }
        if (!up) {
            if (phase != Off && phase != Waiting && phase != Failed) typec_log("the channel closed, starting again when it is back");
            withdraw();
        }
        if (gaveUp) {
            phase = Failed;
            return;
        }
        phase = Waiting;
        failures = 0;
        startAt = ms + kStartDelay;             // the battery's own "tell me about changes" and the DisplayPort driver's go first
    }

    // ---- the firmware's messages

    static uint32_t word(const uint8_t *p) {return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;}

    void receive(const uint8_t *m, uint32_t bytes, uint64_t ms)
    {
        if (!enabled || bytes < 12 || word(m) != kOwner || phase == Off || phase == Failed) return;
        const uint32_t opcode = word(m + 8) & 0xff;
        now = ms;
        if (opcode == kNotice) {                // a connector change, or a command's completion: the CCI tells which
            ++notices;
            if (phase == Idle && stage == Free) ++idleNotices;
            noticed = true;
            return;
        }
        if (opcode == kReadBuf && flight == Read) {
            flight = None;
            const uint32_t size = bytes >= 16 ? bytes - 16 : 0;
            if ((size != kBlock && size != kBlock2) || word(m + bytes - 4)) {
                typec_log("the read of the UCSI block failed (%u bytes, code %u)", bytes, bytes >= 16 ? word(m + bytes - 4) : 0u);
                readFailed();
                return;
            }
            block = size;
            memcpy(data, m + 12, kBlock);
            version = uint16_t(data[0] | data[1] << 8);
            cci = word(data + 4);
            readAt = ms;
            afterRead();
            return;
        }
        if (opcode == kWriteBuf && flight == Write) {
            flight = None;
            const uint32_t code = bytes >= 16 ? word(m + 12) : 1u;
            if (code) {
                typec_log("the firmware refuses command %02x (code %u)", stage == Acking ? kAck : command[0], code);
                failed(true);
                return;
            }
            polledAt = 0;                       // the answer: read at once (the write went, how it went is in the CCI)
        }
    }

    // ---- what to send

    bool next(uint8_t *message, uint32_t *bytes) const
    {
        if (!wanted || flight != None) return false;
        memcpy(message, outgoing, outgoingBytes);
        *bytes = outgoingBytes;
        return true;
    }
    void sent(bool ok, uint64_t ms)
    {
        if (!ok) return;                        // next() gives it again
        wanted = false;
        flight = outgoingBytes == 12 ? Read : Write;
        sentAt = ms;
        if (flight == Read) ++reads;
        else {
            ++writes;
            commandAt = ms;                     // a command's time runs from the moment it went, not from the moment it was composed
        }
    }

    // ---- the state machine, called often

    void step(uint64_t ms)
    {
        now = ms;
        if (!enabled || !up || phase == Off || phase == Failed) return;
        if (flight != None) {                   // a message on the way: its answer, or not
            if (ms - sentAt < kAnswerMs) return;
            ++lost;
            typec_log("no answer to a %s within %llu ms", flight == Read ? "read" : "write", static_cast<unsigned long long>(kAnswerMs));
            const bool write = flight == Write;
            flight = None;
            if (write || stage != Free) {       // the command may have gone through all the same: its CCI tells, until its time is over
                if (!count()) return;
                if (write) commandAt = ms;      // the CCI gets its time: one lost answer is one failure, not two
                polledAt = 0;
                return;
            }
            failed(false);
            return;
        }
        if (wanted) {                           // waiting for a send buffer
            if (ms - wantedSince < kSendMs) return;
            typec_log("no send buffer for %llu ms", static_cast<unsigned long long>(kSendMs));
            wanted = false;
            failed(false);
            return;
        }
        if (phase == Waiting) {
            if (ms < startAt) return;
            phase = Clearing;
            clearingSince = ms;
            read();
            return;
        }
        if (phase == Clearing) {                // busy, or the read is lost: again, for a while
            if (ms - polledAt >= kPoll) read();
            return;
        }
        if (stage != Free) {                    // the command or the ACK went: a look at the CCI after a moment, at once on a notice
            if (ms - commandAt > (stage == Writing ? kCompleteMs : kAnswerMs)) {
                if (stage == Acking) {          // an ACK the firmware does not confirm is a failure, but not one worth insisting on
                    typec_log("the ACK is not confirmed (CCI %08x)", cci);
                    if (!count()) return;
                    finish();
                    return;
                }
                if (cci & kCciBusy) {           // still at it: waited for, not written over (a failure each time, up to kGiveUp)
                    typec_log("command %02x busy for %llu ms (CCI %08x)", command[0], static_cast<unsigned long long>(kCompleteMs), cci);
                    if (!count()) return;
                    commandAt = ms;
                    return;
                }
                typec_log("command %02x does not complete (CCI %08x)", command[0], cci);
                failed(false);
                return;
            }
            if (noticed || ms - polledAt >= kPoll) read();
            return;
        }
        if (phase != Idle) return;
        if (pending) {                          // a round: both connectors' status
            const uint8_t why = pending, who = pendingFor;
            pending = NoRound;
            pendingFor = 0;
            round(why, who);
            return;
        }
        if (noticed) {
            readWhy = ByNotice;
            read();
        } else if (ms - readAt >= kIdlePoll) {
            readWhy = ByPoll;
            read();
        }
    }

private:
    void compose(uint32_t opcode, const uint8_t *control)
    {
        memset(outgoing, 0, sizeof outgoing);
        const uint32_t header[3] = {kOwner, kRequest, opcode};
        memcpy(outgoing, header, sizeof header);
        outgoingBytes = 12;
        if (control) {
            memcpy(outgoing + 12 + 8, control, 8);
            outgoingBytes = 12 + (block ? block : kBlock) + 4;
        }
        wanted = true;
        wantedSince = now;
    }
    void read()
    {
        noticed = false;
        polledAt = now;
        compose(kReadBuf, nullptr);
    }
    void write(const uint8_t *control)
    {
        compose(kWriteBuf, control);
        commandAt = polledAt = now;             // commandAt again when it goes
    }
    void run(const uint8_t *control)            // one command: written, completed, acknowledged
    {
        if (control != command) memcpy(command, control, 8);
        acked = false;
        stage = Writing;
        write(command);
    }
    void status(uint8_t which)
    {
        const uint8_t control[8] = {kGetStatus, 0, which, 0, 0, 0, 0, 0};
        connector = which;
        run(control);
    }
    void acknowledge(uint8_t bits)
    {
        const uint8_t control[8] = {kAck, 0, bits, 0, 0, 0, 0, 0};
        ackBits = bits;
        if (stage != Acking) lastOk = stage == Writing ? lastOk : true;     // the boot loader's leftovers: nothing of ours failed
        stage = Acking;
        acked = false;
        write(control);
    }
    void enable()
    {
        phase = Enabling;
        const uint8_t control[8] = {kSetNotify, 0, uint8_t(kNotifyMask), uint8_t(kNotifyMask >> 8), 0, 0, 0, 0};
        run(control);
    }
    static const char *startedName(uint8_t why)
    {
        return why == ByStart ? "the start" : why == ByPoll ? "the poll" : why == ByNotice ? "a notice" : why == ByChange ? "a change" : why == ByRetry ? "a retry" : "?";
    }
    const char *trustName() const {return trust == 3 ? "both" : trust == 1 ? "bottom" : trust == 2 ? "side" : "none";}
    // A round is asked for; false when it is held back. One that nothing but a notice or an error starts is held back once kQuietMost such
    // rounds in a row found no change, and one for a connector whose shown change the last round for it answered without finding a change
    // in its status (a change the firmware leaves shown): the poll's rounds go on, and a change one finds lets the others through again.
    bool want(uint8_t why, uint8_t who = 0)
    {
        const bool quiet = (why == ByNotice || why == ByRetry) && quietRounds >= kQuietMost, stuck = why == ByChange && who && who == stuckConnector;
        if (quiet || stuck) {
            if (!heldRounds++) {
                if (stuck) typec_log("connector %u's change stays shown after its ACK: rounds for it come with the poll, until its status changes", who);
                else typec_log("%u rounds in a row without a change: from now on rounds come with the poll, until one shows", quietRounds);
            }
            return false;
        }
        if (why == ByRetry && (rounding == ByRetry || pending == ByRetry)) return false;     // one retry, then the poll
        if (!pending || why == ByChange || why == ByPoll) {
            pending = why;
            pendingFor = who;
        }
        return true;
    }
    void round(uint8_t why, uint8_t who = 0)    // both connectors' status, the first now
    {
        rounding = why;
        roundFor = who;
        surveyed = fresh = 0;
        roundChange = false;
        roundCci = cci;
        nextStatus();
    }
    bool nextStatus()                           // the next connector of the round; false when the round is over
    {
        for (unsigned c = 0; c < kConnectors; ++c) {
            if (surveyed & (1u << c)) continue;
            surveyed |= uint8_t(1u << c);
            status(uint8_t(c + 1));
            return true;
        }
        return false;
    }
    void prove(unsigned c, const char *how)
    {
        if (c >= kConnectors || (trust & (1u << c))) return;
        trust |= uint8_t(1u << c);
        typec_log("connector %u (%s): the firmware reports its changes (%s): a \"nothing\" there counts from now on", c + 1, connectorName(c), how);
    }

    void afterRead()
    {
        const unsigned changed = (cci & kCciChange) >> 1;
        if (changed > kConnectors && !oddChanges++) typec_log("the CCI names connector %u, which this tablet has not (CCI %08x)", changed, cci);
        if (phase == Clearing) {
            if (!version) {
                phase = Failed;
                gaveUp = true;
                typec_log("no UCSI here (version 0): the connectors stay unknown");
                return;
            }
            if (cci & kCciBusy) {                           // the boot loader's command still runs
                if (now - clearingSince < kCompleteMs) return;
                typec_log("busy since the boot loader (CCI %08x)", cci);
                failed(false);
                return;
            }
            typec_log("UCSI %u.%u, %u bytes, CCI %08x as found", version >> 8, (version >> 4) & 0xf, block, cci);
            if (cci & (kCciDone | kCciError | kCciChange)) {        // something the boot loader left unanswered: answered first, else nothing goes on
                clearing = true;
                phase = Enabling;
                acknowledge(uint8_t((cci & (kCciDone | kCciError) ? kAckCommand : 0) | (changed ? kAckChange : 0)));
                return;
            }
            enable();
            return;
        }
        if (stage == Writing) {
            if (cci & kCciBusy) return;
            if (!(cci & (kCciDone | kCciError | kCciNotSupported))) return;     // not yet
            completed();
            return;
        }
        if (stage == Acking) {
            if (!(cci & kCciAcked)) return;
            acked = true;
            if (lastOk) failures = 0;                       // the whole operation went: command, completion, ACK
            note(changed);                                  // a change this ACK did not cover, or one it uncovered (the same connector again, too)
            finish();
            return;
        }
        if (phase != Idle) return;
        // The idle read: a change shown, the poll's turn, or a notice that shows nothing.
        const bool served = changed && changed <= kConnectors && want(ByChange, uint8_t(changed));
        if (!served) want(readWhy == ByPoll ? ByPoll : ByNotice);
    }
    void note(unsigned changed)                 // a connector change the CCI shows and nothing acknowledges now: a round follows, unless the
    {                                           // round under way has that connector still to come
        if (changed && changed <= kConnectors && !(rounding && !(surveyed & (1u << (changed - 1))))) want(ByChange, uint8_t(changed));
    }

    void completed()                            // the command under way has its CCI
    {
        const unsigned changed = (cci & kCciChange) >> 1, c = connector - 1;
        uint8_t ack = kAckCommand;
        bool ok = true;
        if (cci & (kCciError | kCciNotSupported)) {
            ++errors;
            ok = false;
            if (command[0] == kGetStatus) {
                statusFailed(c, cci & kCciError ? "an error" : "not supported");
            } else {
                typec_log("command %02x: %s (CCI %08x)", command[0], cci & kCciError ? "error" : "not supported", cci);
                if (command[0] == kSetNotify) {
                    fatal = true;
                    typec_log("UCSI refuses to tell about changes: the connectors stay unknown");
                }
            }
        } else if (command[0] == kGetStatus) {
            const unsigned length = (cci & kCciLength) >> 8;
            if (length >= 4) {
                if (changed == connector) {                 // the change this status answers: the firmware does report this connector's
                    ack |= kAckChange;
                    prove(c, "a connector change in the CCI, answered by its status");
                }
                tell(connector, data + 16, length);
            } else {
                ok = false;
                statusFailed(c, "too short");
            }
        } else if (command[0] == kSetNotify) {
            typec_log("told about connect changes (CCI %08x)", cci);
        }
        if (!(ack & kAckChange)) note(changed);             // a change this ACK does not cover is looked at next
        lastOk = ok;
        if (!ok && ++failures >= kGiveUp) fatal = true;
        acknowledge(ack);
    }
    void statusFailed(unsigned c, const char *how)         // GET_CONNECTOR_STATUS erred, or answered too little
    {
        if (c >= kConnectors) return;
        ++errorsFor[c];
        const unsigned n = ++statusErrors[c];
        if (n <= kErrorsMost || n % 30 == 0) {
            typec_log("connector %u (%s): no status, %s (CCI %08x), %u in a row", c + 1, connectorName(c), how, cci, n);
        }
        if (n == kErrorsMost && (known & (1u << c))) {      // what it said about this connector is no longer current
            Report r = {};
            r.connector = c;
            if (report) report(context, r);
            known &= uint8_t(~(1u << c));
            told[c] = false;
            typec_log("connector %u (%s): unknown to the USB driver until its status answers again", c + 1, connectorName(c));
        }
        if (n < kErrorsMost) want(ByRetry);                 // once more now; beyond that the poll asks again
    }

    void finish()                               // after the ACK
    {
        stage = Free;
        if (fatal) {
            giveUp();
            return;
        }
        if (clearing) {
            clearing = false;
            enable();
            return;
        }
        if (phase == Enabling) {
            phase = Surveying;
            round(ByStart);
            return;
        }
        if (rounding && nextStatus()) return;
        if (rounding) {                                     // the round is over: its line
            ++rounds;
            if (roundChange) quietRounds = 0;
            else if (rounding == ByNotice || rounding == ByRetry) ++quietRounds;
            else if (rounding == ByChange && roundFor) stuckConnector = roundFor;      // its change was answered, and its status shows none
            char one[24], two[24];
            statusText(0, one, sizeof one);
            statusText(1, two, sizeof two);
            typec_log("round %u by %s: CCI %08x; connector 1: %s, connector 2: %s; %u notices (%u idle), changes %u/%u, errors %u/%u; trusted: %s",
                      rounds, startedName(rounding), roundCci, one, two, notices, idleNotices, changesFor[0], changesFor[1], errorsFor[0], errorsFor[1],
                      trustName());
            rounding = NoRound;
        }
        if (phase == Surveying) {
            phase = Idle;
            typec_log("connectors reported: %s%s; now following changes", known & 1 ? "bottom " : "", known & 2 ? "side" : "");
        }
    }
    void statusText(unsigned c, char *text, size_t size) const
    {
        if (fresh & (1u << c)) snprintf(text, size, "%08x %08x", words[c][0], words[c][1]);
        else snprintf(text, size, "no answer");
    }

    void tell(uint8_t which, const uint8_t *s, unsigned length)
    {
        const unsigned c = which - 1;
        if (c >= kConnectors) return;
        const uint32_t first = word(s), second = length >= 8 ? word(s + 4) : 0;
        const uint16_t flags = uint16_t(s[2] | s[3] << 8);
        Report r = {};
        r.connector = c;
        r.known = true;
        r.partner = uint8_t(flags >> 13);
        r.present = (flags & 8) && r.partner != kPartnerCable;
        r.monitor = r.present && (flags & (2u << 5));
        r.provider = r.present && (flags & 16);
        if (told[c] && ((words[c][0] ^ first) & kStatusConnected)) {   // the connect status differs from the last one read
            ++changes;
            ++changesFor[c];
            roundChange = true;
            if (stuckConnector == which) stuckConnector = 0;
            prove(c, "a connect status that differs from the last one");
        }
        words[c][0] = first;
        words[c][1] = second;
        told[c] = true;
        fresh |= uint8_t(1u << c);
        statusErrors[c] = 0;
        r.trusted = trust & (1u << c);
        if (!(known & (1u << c)) || present[c] != r.present || monitor[c] != r.monitor) {
            typec_log("connector %u (%s): %s%s%s%s", which, connectorName(c), r.present ? "a plug" : "nothing",
                      !r.present ? "" : r.partner == 1 ? ", a host or a charger" : r.partner == 2 || r.partner == 4 ? ", a device" : r.partner == 5 ? ", debug" : r.partner == 6 ? ", audio" : "",
                      !r.present ? "" : r.monitor ? ", in an alternate mode" : r.provider ? ", powered by the tablet" : ", powers the tablet",
                      !r.present && !r.trusted ? " (not trusted until the firmware shows a change there)" : "");
        }
        known |= uint8_t(1u << c);
        present[c] = r.present;
        monitor[c] = r.monitor;
        if (report) report(context, r);
    }
    void withdraw()                             // the connectors are unknown again to whoever listens; what the firmware showed is forgotten
    {
        for (unsigned c = 0; c < kConnectors; ++c) {
            if (known & (1u << c)) {
                Report r = {};
                r.connector = c;
                if (report) report(context, r);
            }
            told[c] = false;
            statusErrors[c] = 0;
            words[c][0] = words[c][1] = 0;
        }
        known = trust = stuckConnector = 0;
        quietRounds = heldRounds = 0;
    }
    void giveUp()
    {
        phase = Failed;
        gaveUp = true;
        wanted = false;
        flight = None;
        stage = Free;
        typec_log("given up for this boot (%u reads, %u writes, %u notices, %u lost, %u errors)", reads, writes, notices, lost, errors);
        withdraw();
    }
    bool count()                                // one failure more; false when that was the last one
    {
        if (++failures < kGiveUp) return true;
        giveUp();
        return false;
    }
    void readFailed()                           // the block did not come: read again, never the command again (it may well have gone through)
    {
        flight = None;
        if (!count()) return;
        polledAt = 0;
        if (phase == Idle && stage == Free) readAt = 0;
    }
    void failed(bool refused)                   // a write that did not go through, or a command that did not complete: once more, up to kGiveUp times in a row
    {
        flight = None;
        wanted = false;
        if (!count()) return;
        if (clearing && refused) {              // the boot loader's leftovers are not ours to insist on
            clearing = false;
            stage = Free;
            enable();
            return;
        }
        if (stage == Acking) acknowledge(ackBits);
        else if (stage == Writing) run(command);
        else if (phase == Clearing || phase == Idle) read();    // a read that found no send buffer: again, now
    }
};

}  // namespace baldur_typec

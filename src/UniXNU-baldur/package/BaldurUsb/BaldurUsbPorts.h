// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// The two connectors and the controller's root ports. One controller serves both connectors; its USB 2 data lines go through a switch to one
// of them at a time, its USB 3 lines only to the bottom one.
#include <stdint.h>
#include "BaldurUsbBoard.h"
#include "BaldurUsbIo.h"

namespace {

enum : unsigned {Bottom = 0, Side = 1, Automatic = 2};
inline const char *connectorName(unsigned c) {return c == Bottom ? "bottom" : c == Side ? "side" : "automatic";}

// Which connector the USB 2 lines go to. A fixed choice (0, 1) never touches the other connector's lines, so a charger there cannot notice.
//
// Automatic (2) looks at both connectors in turn every 2 s until a device answers, as long as nothing is known about them. What the power
// firmware reports about the connectors (BaldurUsbPlugs.h: the DisplayPort driver tells about the bottom one from the firmware's alternate mode
// notices, the battery driver with baldur-typec=1 about both through UCSI) gives each connector a rank, and the lines go to the highest:
//   3  a plug that is not a monitor; of two the newest wins, of two reported at the same moment the bottom one
//   2  a DisplayPort monitor: its own hub counts less than whatever is on the other connector
//   0  nothing, or a plug on which nothing answered: a charger, a computer
// A plug the lines have not been on yet gets kAnswer ms from the move for a device to answer (a USB 2 root port enabled: a device went through
// its reset); when none does, the plug is silent until it is pulled and the lines go back where they were. So a charger at the bottom takes the
// lines from a keyboard at the side for about kAnswer ms at most, and a recognised monitor's hub never takes them from one. A plug that goes
// takes its marks with it; a trial ends with the plug it was for. A connector nobody reports on counts by what answers on it while the lines are
// there (USB 3 at the bottom counts too): a device that went through its reset there, then what macOS has on the lines; what macOS still lists
// of the connector left behind does not count. The lines never look at a connector reported empty or found silent, and never leave a storage
// device: no move while one is on the lines (held). From a recognised monitor's hub that carries nothing macOS drives (hubs apart: no keyboard,
// mouse, storage, network or sound adapter), an unknown connector is looked at now and then (peek), since otherwise a plug there would never be
// found: the owner's hub plugged in after the monitor (log 164, where UCSI never reported it).
class Connector {
public:
    enum Why : uint8_t {Stayed, Looking, Usb3, PlugThere, MonitorThere, NothingAnswered, PlugGone, Monitor, Held, Peek, NothingThere, EmptyHere};
    struct Look {
        bool usb2, usb3;                    // something is connected to such a root port
        bool enabled;                       // the USB 2 root port is connected and enabled: a device on the lines went through its reset
        bool answered;                      // macOS has a device on the USB 2 lines (a low, full or high speed one; not a SuperSpeed one)
        bool storage;                       // one of them is a storage device
        bool busy;                          // one of them, other than a hub, has a driver or a program on it: a keyboard, a mouse, an adapter
        uint8_t known, present, monitor;    // bit per connector, the sources merged; a connector not in known is unknown
        uint8_t replug;                     // bit per connector: the plug went and came between two looks
        uint64_t arrivedAt[2];              // when the plug there was first reported, ms (0: not known)
    };
    static constexpr uint64_t kAnswer = 3000, kSettle = 700, kMoved = 150, kGrace = 1000;         // ms, the plugs
    static constexpr uint64_t kPeek = 800, kVisitMax = 10000;                                      // ms, the looks from a monitor's hub

private:
    static constexpr uint64_t kLook = 2000, kAfterDevice = 3000, kPatience = 15000, kAvoid = 600000;    // ms, looking around
    unsigned mode_ = Side, now_ = Side, from_ = Side;
    uint64_t decide_ = 0, strange_ = 0, avoid_[2] = {};
    uint8_t known_ = 0, present_ = 0, monitor_ = 0;
    uint64_t arrived_[2] = {}, emptiedAt_[2] = {}, movedAt_ = 0, trialUntil_ = 0, lastAnswer_ = 0, enabledSince_ = 0, quietSince_ = 0;
    uint64_t connectedAt_ = 0;                                              // since when the USB 2 root port shows the connector's plug
    bool tried_[2] = {}, silent_[2] = {}, answered_[2] = {};
    bool trying_ = false, usb3_ = false, heldSaid_ = false, gone_ = false, visiting_ = false;
    bool enabledSeen_ = false;                                              // a device went through its reset on this connector since the move
    uint64_t visitAt_ = 0, visitGap_ = kLook;
    Why why_ = Stayed;

    static uint8_t bit(unsigned c) {return uint8_t(1u << c);}
    bool known(unsigned c) const {return known_ & bit(c);}
    bool present(unsigned c) const {return present_ & bit(c);}
    bool empty(unsigned c) const {return known(c) && !present(c);}         // reported empty

    // The reports against the last ones: a plug that came is new and untried, one that went takes its marks with it, a trial ends with its plug.
    void ingest(uint64_t ms, const Look &look)
    {
        for (unsigned c = 0; c < 2; ++c) {
            const bool knowsNow = look.known & bit(c), knew = known(c), was = present(c), is = knowsNow && (look.present & bit(c));
            if (knew && !knowsNow) {                                        // withdrawn: not a plug that went; back to what answers, and to looking around
                tried_[c] = silent_[c] = false;
                if (c == now_) trying_ = false;
            }
            const bool arrival = is && (!was || (look.replug & bit(c))), departure = knowsNow && was && !is;
            if (arrival || departure) {
                // The first report of a plug that has answered already (a keyboard found by looking around, reported by a late UCSI round):
                // the plug is as old as its first answer, not as new as the report, else it would beat a plug that came after it.
                const bool confirms = arrival && !knew && answered_[c] && arrived_[c] && !(look.replug & bit(c));
                tried_[c] = silent_[c] = answered_[c] = false;
                avoid_[c] = 0;                                              // what was left alone there went, or is a reported plug now
                if (arrival) arrived_[c] = confirms ? arrived_[c] : look.arrivedAt[c] ? look.arrivedAt[c] : ms;
                else emptiedAt_[c] = ms;
                if (c == now_) {
                    trying_ = false;
                    gone_ = departure;                                  // the plug the lines were on went
                    if (arrival) {                                      // a plug where the lines are: its devices get their time before any look elsewhere
                        visitAt_ = ms + kAnswer;
                        visitGap_ = kLook;
                    }
                }
            }
            known_ = uint8_t(knowsNow ? known_ | bit(c) : known_ & ~bit(c));
            present_ = uint8_t(is ? present_ | bit(c) : present_ & ~bit(c));
            monitor_ = uint8_t(is && (look.monitor & bit(c)) ? monitor_ | bit(c) : monitor_ & ~bit(c));
        }
    }
    // What answers on the connector the lines are on. A root port enabled counts for kPatience ms, then only a device macOS has, and that only
    // once a root port enabled has shown a device to be on this connector since the move: macOS takes a moment to let the devices of the
    // connector left behind go. A connector reported empty is not believed for kGrace ms after that report (the root port is slower to see
    // the plug go than the firmware).
    void listen(uint64_t ms, const Look &look)
    {
        const bool settled = ms >= movedAt_ + kMoved;                      // the root port shows the new connector, not the old one
        if (look.enabled && settled) {
            if (!enabledSince_) enabledSince_ = ms;
            enabledSeen_ = true;
        } else {
            enabledSince_ = 0;
        }
        if (!look.usb2 || !settled) connectedAt_ = 0;
        else if (!connectedAt_) connectedAt_ = ms;
        const bool provisional = enabledSince_ && ms < enabledSince_ + kPatience;
        const bool graced = empty(now_) && ms < emptiedAt_[now_] + kGrace;
        const bool answers = look.usb2 && settled && (provisional || (enabledSeen_ && look.answered)) && !graced;
        if (answers) {
            if (!answered_[now_] && !known(now_)) arrived_[now_] = ms;
            answered_[now_] = true;
            lastAnswer_ = ms;
            quietSince_ = 0;
            if (trying_ && look.enabled) {
                trying_ = false;
                tried_[now_] = true;
            }
        } else if (!look.usb2) {
            quietSince_ = 0;
            if (settled && ms >= lastAnswer_ + kAfterDevice) answered_[now_] = false;        // nothing left on it
        } else if (settled) {                                               // connected and mute
            if (!quietSince_) quietSince_ = ms;
            else if (ms - quietSince_ >= kPatience) {
                answered_[now_] = false;
                if (!known(now_)) avoid_[now_] = ms + kAvoid;               // a data line held up by nothing that speaks: not again for a while
            }
        }
        usb3_ = look.usb3;
        if (usb3_ && !known(Bottom) && !answered_[Bottom] && !arrived_[Bottom]) arrived_[Bottom] = ms;   // USB 3: something at the bottom
    }
    int rank(unsigned c) const
    {
        if (silent_[c]) return 0;
        if (known(c)) return present(c) ? ((monitor_ & bit(c)) ? 2 : 3) : 0;    // reported empty: never a place to move to
        return answered_[c] || (c == Bottom && usb3_) ? 3 : 0;              // unknown: what answers counts
    }
    int best(uint64_t ms) const                                             // the connector the lines belong on; -1: no plug asks for them
    {
        int r[2] = {rank(Bottom), rank(Side)};
        if (empty(now_) && answered_[now_] && ms - lastAnswer_ < kAfterDevice) r[now_] = 3;     // reported empty, but something answers: stay
        if (r[0] < 2 && r[1] < 2) return -1;
        if (r[0] != r[1]) return r[0] > r[1] ? int(Bottom) : int(Side);
        return arrived_[Side] > arrived_[Bottom] ? int(Side) : int(Bottom);
    }
    bool settled(unsigned c, uint64_t ms) const             // a plain plug's report has had the moment a monitor's "DisplayPort" report needs
    {
        return !known(c) || (monitor_ & bit(c)) || ms >= arrived_[c] + kSettle;
    }
    void move(unsigned to, uint64_t ms, Why why)
    {
        from_ = now_;
        now_ = to;
        movedAt_ = ms;
        why_ = why;
        strange_ = enabledSince_ = quietSince_ = connectedAt_ = 0;
        heldSaid_ = gone_ = visiting_ = enabledSeen_ = false;
        decide_ = ms + kLook;
        visitAt_ = ms + kAnswer;                                        // a monitor's hub gets that long before the first look elsewhere
        visitGap_ = kLook;
        trying_ = known(to) && present(to) && !tried_[to];                // an untried plug: its time runs from the move
        trialUntil_ = ms + kAnswer;
    }
    Why whyTo(unsigned to) const
    {
        if (gone_ && arrived_[to] <= emptiedAt_[now_]) return PlugGone;  // the plug here went, the other was there already: back to it
        if ((monitor_ & bit(now_)) && rank(to) == 3 && arrived_[to] <= arrived_[now_]) return Monitor;
        return rank(to) == 2 ? MonitorThere : PlugThere;
    }
    // A storage device is on the lines (macOS has it with its driver, and the root port still shows the plug): no move pulls it mid-write,
    // whatever asks for the lines. Said once per occasion.
    bool held(uint64_t ms, const Look &look)
    {
        if (!(look.storage && look.usb2 && ms >= movedAt_ + kMoved)) return false;
        if (!heldSaid_) why_ = Held;
        heldSaid_ = true;
        return true;
    }
    // The lines are on a recognised monitor's hub and nobody reports on the other connector (no UCSI, or one not yet trusted): a plug there would
    // never be found, so the other connector gets a look now and then (kPeek ms when nothing is connected there, kAnswer when something is), at
    // growing intervals up to kVisitMax, unless something macOS drives hangs on the monitor's hub: that is not interrupted.
    bool peek(uint64_t ms, const Look &look)
    {
        const unsigned other = now_ ^ 1u;
        if (rank(now_) != 2 || known(other) || silent_[other] || ms < avoid_[other] || ms < visitAt_ || look.storage || look.busy) return false;
        const uint64_t gap = visitGap_;
        move(other, ms, Peek);
        visitGap_ = gap;                                                // the interval grows across the looks, until something is found
        visiting_ = true;
        return true;
    }
    // As long as a connector is unknown and nothing answers: both in turn, every kLook ms (the first versions' only rule); never onto a
    // connector reported empty or found silent.
    unsigned lookAround(uint64_t ms, const Look &look)
    {
        if (look.usb2 && look.answered) {
            strange_ = 0;
            decide_ = ms + kAfterDevice;
            return now_;
        }
        if (look.usb2) {                                // a device that does not answer yet, or a charger that holds a data line up
            if (!strange_) strange_ = ms;
            if (ms - strange_ < kPatience) return now_;
            avoid_[now_] = ms + kAvoid;                 // its handshake with the charger chip must not be disturbed again and again
            strange_ = 0;
            decide_ = ms;
        }
        strange_ = 0;
        if (ms < decide_) return now_;
        decide_ = ms + kLook;
        const unsigned other = now_ ^ 1u;
        if (ms >= avoid_[other] && !empty(other) && !silent_[other] && !held(ms, look)) move(other, ms, Looking);
        return now_;
    }

public:
    unsigned now() const {return now_;}
    unsigned from() const {return from_;}          // where the lines came from with the last move
    Why why() const {return why_;}                 // of the last call: why the lines moved, or Stayed; Held and NothingAnswered may come without a move
    bool automatic() const {return mode_ == Automatic;}
    bool trying() const {return trying_;}

    void begin(unsigned mode, uint64_t ms, const Look &plugs)       // plugs: what the reports said before the host was up
    {
        mode_ = mode > Automatic ? unsigned(Side) : mode;
        now_ = from_ = mode_ == Bottom ? unsigned(Bottom) : unsigned(Side);
        decide_ = ms + kLook;
        strange_ = avoid_[0] = avoid_[1] = movedAt_ = trialUntil_ = lastAnswer_ = enabledSince_ = quietSince_ = connectedAt_ = 0;
        known_ = present_ = monitor_ = 0;
        for (unsigned c = 0; c < 2; ++c) tried_[c] = silent_[c] = answered_[c] = false, arrived_[c] = emptiedAt_[c] = 0;
        trying_ = usb3_ = heldSaid_ = gone_ = visiting_ = enabledSeen_ = false;
        visitAt_ = 0;
        visitGap_ = kLook;
        why_ = Stayed;
        ingest(ms, plugs);                                              // with the reports' own times: a plug just reported still settles
    }

    unsigned next(uint64_t ms, const Look &look)
    {
        why_ = Stayed;
        if (mode_ != Automatic) return now_;
        ingest(ms, look);
        listen(ms, look);
        if (!look.storage) heldSaid_ = false;
        const unsigned other = now_ ^ 1u;
        if (visiting_) {                                                // a look at an unknown connector from a monitor's hub
            if (answered_[now_] || known(now_)) {
                visiting_ = false;                                      // something answers, or a report came: the usual rule from here
                if (known(now_) && present(now_) && !tried_[now_] && connectedAt_) {     // reported now, connected since the look: its time runs from then
                    trying_ = true;
                    trialUntil_ = connectedAt_ + kAnswer;
                }
            } else if (ms < movedAt_ + (look.usb2 ? kAnswer : kPeek)) {
                return now_;
            } else {
                if (look.usb2) avoid_[now_] = ms + kAvoid;              // connected and mute: a charger, a computer; not again for a while
                const uint64_t gap = visitGap_;
                visiting_ = false;
                if (rank(other) >= 2) {                                 // the hub the look left is still there: back to it
                    move(other, ms, NothingThere);
                    visitAt_ = ms + gap;
                    visitGap_ = gap * 2 > kVisitMax ? kVisitMax : gap * 2;
                }                                                       // else it went meanwhile: nowhere to go back to, the usual rule from here
                return now_;
            }
        }
        if (trying_) {
            // The plug under trial lost its rank meanwhile: a better or newer plug at the other connector, or it turned out to be a monitor.
            if ((rank(other) > rank(now_) || (rank(other) >= 2 && rank(other) == rank(now_) && arrived_[other] > arrived_[now_])) && settled(other, ms)) {
                if (held(ms, look)) return now_;
                move(other, ms, (monitor_ & bit(now_)) ? Monitor : PlugThere);
                return now_;
            }
            if (ms < trialUntil_) return now_;
            trying_ = false;
            tried_[now_] = silent_[now_] = true;                        // nothing answered in time: back where the lines were
            why_ = NothingAnswered;
            if (held(ms, look)) return now_;
            const int back = best(ms);
            if (back >= 0 && unsigned(back) != now_) move(unsigned(back), ms, NothingAnswered);
            else if (!silent_[other] && ms >= avoid_[other]) move(other, ms, NothingAnswered);     // back where they were, empty or not
            return now_;                                                // else: the other connector holds a silent plug too; this one keeps the lines, why_ says so
        }
        if (known(now_) && present(now_) && !tried_[now_]) {           // a plug reported on the connector the lines are on: it gets its time
            trying_ = true;
            trialUntil_ = ms + kAnswer;
            return now_;
        }
        const int wanted = best(ms);
        if (wanted >= 0 && unsigned(wanted) != now_) {
            if (!settled(unsigned(wanted), ms)) return now_;
            if (held(ms, look)) return now_;
            move(unsigned(wanted), ms, whyTo(unsigned(wanted)));
            return now_;
        }
        if (wanted >= 0) {                                              // the lines are where they belong
            peek(ms, look);
            return now_;
        }
        if (empty(now_) && !known(other) && !silent_[other] && ms >= avoid_[other]) {       // nothing here, as reported; the other may hold something
            if (held(ms, look)) return now_;
            move(other, ms, gone_ ? PlugGone : EmptyHere);
            return now_;
        }
        if (known_ == (bit(Bottom) | bit(Side))) return now_;           // nothing to look for
        return lookAround(ms, look);
    }
};

class SwitchPin {
    Window pin_ = {};
    uint32_t foundConfig_ = 0, foundLevel_ = 0;
    bool taken_ = false;

public:
    bool open() {return pin_.open(kSwitchPinPa, 0x1000);}
    unsigned level() const {return pin_.get(4) & 1u;}
    uint32_t config() const {return pin_.get(0);}
    void select(unsigned connector)
    {
        if (!taken_) {
            foundConfig_ = pin_.get(0);
            foundLevel_ = pin_.get(4);
            taken_ = true;
        }
        pin_.change(4, 2u, connector == Side ? 2u : 0u);            // the level first, then the pin as an output
        pin_.change(0, 0xfu << 2 | 3u, 1u | 1u << 9);               // GPIO function, pull-down, output enable
    }
    void giveBack()
    {
        if (!taken_) return;
        pin_.put(4, foundLevel_ & 2u);
        pin_.put(0, foundConfig_);
        taken_ = false;
    }
};

struct RootPorts {
    static constexpr unsigned kMost = 8;
    uint32_t operational = 0, runtime = 0;
    unsigned count = 0;
    uint32_t usb3 = 0;                                              // bit per port

    bool find(const Window &xhci)
    {
        const uint32_t capability = xhci.get(0), structure = xhci.get(4), extended = (xhci.get(0x10) >> 16) * 4;
        operational = capability & 0xff;
        runtime = xhci.get(0x18) & ~0x1fu;
        count = structure >> 24;
        usb3 = 0;
        if (operational < 0x20 || !count || count > kMost || operational + 0x400 + 0x10 * count > kXhciBytes || runtime + 0x80 > kXhciBytes) {
            return false;
        }
        uint32_t at = extended;
        for (unsigned i = 0; i < 32 && at && at + 12 <= kXhciBytes; ++i) {
            const uint32_t head = xhci.get(at);
            if ((head & 0xff) == 2) {                               // supported protocol: which ports speak it
                const uint32_t range = xhci.get(at + 8), first = range & 0xff, ports = (range >> 8) & 0xff;
                for (uint32_t p = first; (head >> 24) == 3 && p && p < first + ports && p <= count; ++p) usb3 |= 1u << (p - 1);
            }
            const uint32_t next = ((head >> 8) & 0xff) * 4;
            at = next ? at + next : 0;
        }
        return true;
    }
    uint32_t status(const Window &xhci, unsigned port) const {return xhci.get(operational + 0x400 + 0x10 * port);}     // port from 0
    bool isUsb3(unsigned port) const {return (usb3 >> port) & 1u;}
};

inline bool connected(uint32_t portsc) {return portsc & 1u;}
// The parts of a port's status worth a line when they change: connected, enabled, over-current, resetting, link state, power, speed.
constexpr uint32_t kPortNews = 0x3ffb;
inline const char *speedName(uint32_t portsc)
{
    static const char *const names[] = {"no speed", "full speed", "low speed", "high speed", "5 Gbit/s", "10 Gbit/s"};
    const uint32_t speed = (portsc >> 10) & 0xf;
    return speed < 6 ? names[speed] : "unknown speed";
}

}  // namespace

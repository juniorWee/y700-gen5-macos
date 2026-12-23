// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// The controller: SD Host Controller registers (the SD Association's simplified specification) with Qualcomm's additions behind 0x200. It is
// polled; its interrupt lines stay off. The card's clock comes undivided from the clock controller. Changes of power and signal voltage are a
// question of the controller that the driver answers after it has set the rails.
#include "BaldurSdPower.h"

namespace {

enum class Sd : uint8_t {Ok, NoAnswer, BadAnswer, NoData, BadData, Dma, Stuck, Gone, Refused, Power, NotForUs, Changed};

inline const char *word(Sd why)
{
    constexpr const char *kWords[] = {"ok", "no answer", "garbled answer", "data timeout", "data checksum", "DMA error", "stuck", "card gone",
                                      "refused by the card", "power", "not supported", "another card"};
    return kWords[unsigned(why)];
}

enum class Reply : uint8_t {None, R1, R1b, R2, R3, R6, R7};

struct Command {
    uint8_t index;
    uint32_t argument;
    Reply kind;
    uint32_t reply[4] = {};                             // R2: bits 127..0, the highest first; its checksum byte is 0
};

struct Data {
    uint8_t *at;                                        // in the pool when dma
    uint32_t blocks, blockBytes;
    bool write, dma;
};

// Memory the controller may use: data and descriptors, both seen by it at 32-bit addresses.
struct Pool {
    uint8_t *data = nullptr;
    uint32_t bytes = 0, dataAddress = 0;
    uint32_t *list = nullptr;                           // descriptors, one 4 KiB page
    uint32_t listAddress = 0;
};

class Host {
    enum : uint32_t {
        BlockSize = 0x04, Argument = 0x08, Transfer = 0x0c, CommandReg = 0x0e, Answer = 0x10, Port = 0x20, State = 0x24, Control = 0x28,
        PowerControl = 0x29, ClockControl = 0x2c, Timeout = 0x2e, Reset = 0x2f, Events = 0x30, EventsOn = 0x34, SignalsOn = 0x38,
        Control2 = 0x3e, Abilities = 0x40, AdmaError = 0x54, AdmaAddress = 0x58, Version = 0xfe,
        DllConfig = 0x200, DllStatus = 0x208, Vendor = 0x20c, VendorAbilities = 0x21c, PowerStatus = 0x240, PowerMask = 0x244,
        PowerClear = 0x248, PowerAnswer = 0x24c, Vendor3 = 0x250, DllConfig2 = 0x254, DllConfig3 = 0x258, DdrConfig = 0x25c,
        CoreVersion = 0x318, DllUserControl = 0x388,
    };
    enum : uint32_t {                                   // Events
        CommandDone = 1u << 0, DataDone = 1u << 1, MayWrite = 1u << 4, MayRead = 1u << 5, Failed = 1u << 15,
        CommandTimeout = 1u << 16, CommandCrc = 1u << 17, CommandEnd = 1u << 18, CommandIndex = 1u << 19, DataTimeout = 1u << 20, DataCrc = 1u << 21,
        DataEnd = 1u << 22, AdmaFailed = 1u << 25, AllEvents = 0x02ff0000u | 0x33u,
        CommandFailures = CommandTimeout | CommandCrc | CommandEnd | CommandIndex, AnyFailure = 0xffff0000u,
    };
    enum : uint32_t {ResetAll = 1, ResetCommand = 2, ResetData = 4};
    enum : uint32_t {BusOff = 1, BusOn = 2, SignalToLow = 4, SignalToHigh = 8, PowerEvents = 15};
    static constexpr uint32_t kAdma64 = 3u << 3, kAdma32 = 2u << 3;

    Window hc_ = {};
    Clocks &clocks_;
    Pins &pins_;
    Requests &requests_;
    bool up_ = false, low_ = false, wide_ = false, fast_ = false, tuned_ = false, looked_ = false, dozing_ = false;
    unsigned rate_ = 0;
    uint8_t phase_ = 0;

    bool reset(uint32_t what)
    {
        st8(hc_.va + Reset, uint8_t(what));
        Patience patience(100000);
        while (ld8(hc_.va + Reset) & what) {
            if (what == ResetAll) answerPower(0);
            if (!patience.step()) {
                sd_log("reset %u does not end (%02x)", what, ld8(hc_.va + Reset));
                return false;
            }
        }
        return true;
    }

    // Takes what the controller asks for, sets the rails and says so. Returns the events seen.
    uint32_t answerPower(uint32_t expected)
    {
        uint32_t seen = 0;
        Patience patience(expected ? 20000 : 0);
        do {
            const uint32_t now = hc_.get(PowerStatus) & PowerEvents;
            if (!now) continue;
            for (unsigned i = 0; i < 10 && (hc_.get(PowerStatus) & now); ++i) {     // the first clear can get lost
                hc_.put(PowerClear, now);
                sd_pause(10);
            }
            uint32_t answer = 0;
            if (now & (BusOn | BusOff)) answer |= rails(now & BusOn, false) ? 1u : 2u;
            if (now & (SignalToLow | SignalToHigh)) answer |= rails(true, now & SignalToLow) ? 4u : 8u;
            hc_.put(PowerAnswer, answer);
            if (now & (SignalToLow | SignalToHigh | BusOn)) hc_.change(Vendor, 1u << 16, 1u << 15 | (now & SignalToLow ? 1u << 16 : 0));   // pads
            seen |= now;
        } while (expected && (seen & expected) != expected && patience.step());
        return seen;
    }

    bool railsOn_ = false, railsLow_ = false, railsOk_ = true;
    bool rails(bool on, bool low)                       // the card's supply first and last, so that it never lives on its signal lines
    {
        if (railsOk_ && on == railsOn_ && (!on || low == railsLow_)) return true;
        const uint32_t signal = low ? kSignalLow : kSignalHigh;
        if (on && railsOn_) railsOk_ = requests_.rail(requests_.signalRail, signal);
        else if (on) railsOk_ = requests_.rail(requests_.cardRail, kCardMillivolts) && requests_.rail(requests_.signalRail, signal);
        else {
            const bool first = requests_.rail(requests_.signalRail, 0);
            railsOk_ = requests_.rail(requests_.cardRail, 0) && first;
        }
        railsOn_ = on;
        railsLow_ = low;
        return railsOk_;
    }

    static Sd failure(uint32_t events)
    {
        if (events & CommandTimeout) return Sd::NoAnswer;
        if (events & CommandFailures) return Sd::BadAnswer;
        if (events & AdmaFailed) return Sd::Dma;
        if (events & DataTimeout) return Sd::NoData;
        if (events & (DataCrc | DataEnd)) return Sd::BadData;
        return Sd::Stuck;
    }

    // Until one of the events, or a failure. A card that is pulled ends every wait. blocks: the time counts anew whenever the controller
    // has moved on, so a slow card is not taken for a dead one; total bounds that.
    Sd await(uint32_t wanted, uint32_t limitUs, bool blocks)
    {
        Patience whole(blocks ? 30000000 : limitUs);
        uint64_t moved = sd_now();
        uint32_t left = 0xffffffff;
        for (unsigned turn = 0;; ++turn) {
            const uint32_t events = hc_.get(Events);
            if (events & (AnyFailure | Failed)) {
                hc_.put(Events, events);
                lastEvents_ = events;
                return failure(events);
            }
            if (events & wanted) {
                hc_.put(Events, events & wanted);
                return Sd::Ok;
            }
            if (turn % 16 == 15) {
                if (!pins_.present() && pins_.gone()) return Sd::Gone;
                const uint32_t now = blocks ? hc_.get(BlockSize) >> 16 : 0;
                if (now != left) {
                    left = now;
                    moved = sd_now();
                }
                if (sd_now() - moved >= limitUs) return Sd::NoData;
            }
            if (!whole.step()) return blocks ? Sd::NoData : Sd::Stuck;
        }
    }

    void build(const Data &data)
    {
        const uint32_t width = wideList ? 3 : 2;        // words: length and kind, address, and its upper half
        uint32_t left = data.blocks * data.blockBytes, at = pool.dataAddress + uint32_t(data.at - pool.data), n = 0;
        while (left) {
            const uint32_t part = left < 32768 ? left : 32768;
            left -= part;
            pool.list[n * width] = part << 16 | 2u << 4 | 1u | (left ? 0 : 2u);     // transfer, valid, last
            pool.list[n * width + 1] = at;
            if (wideList) pool.list[n * width + 2] = 0;
            at += part;
            ++n;
        }
        sd_care(pool.list, n * width * 4);
    }

    Sd port(const Data &data)                           // word by word, by this processor
    {
        for (uint32_t block = 0; block < data.blocks; ++block) {
            const Sd why = await(data.write ? MayWrite : MayRead, data.write ? kWriteUs : kReadUs, false);
            if (why != Sd::Ok) return why == Sd::Stuck ? Sd::NoData : why;
            uint8_t *at = data.at + block * data.blockBytes;
            for (uint32_t i = 0; i < data.blockBytes; i += 4) {
                uint32_t value = 0;
                if (data.write) {
                    memcpy(&value, at + i, 4);
                    hc_.put(Port, value);
                } else {
                    value = hc_.get(Port);
                    memcpy(at + i, &value, 4);
                }
            }
        }
        return Sd::Ok;
    }

    uint32_t lastEvents_ = 0;

    // The delay line for clocks over 100 MHz.
    bool delayLine()
    {
        const uint32_t vendor = hc_.get(Vendor);
        hc_.put(Vendor, vendor & ~2u);                  // no power saving meanwhile
        hc_.clear(DllConfig, 1u << 18);
        hc_.set(DllConfig2, 1u << 21);
        hc_.set(DllConfig, 1u << 30);
        hc_.set(DllConfig, 1u << 29);
        hc_.put(DllConfig3, kDllConfig3);
        hc_.put(DllUserControl, kDllUserControl);
        hc_.put(DdrConfig, kDdrConfig);
        const uint32_t cycles = hc_.get(DllConfig2) & 1u << 18 ? 8 : 4;
        const uint32_t ratio = uint32_t((uint64_t(clocks_.hz) * cycles + 9600000) / 19200000);
        hc_.change(DllConfig2, 0xffu << 10, (ratio & 0xff) << 10);
        sd_pause(5);
        hc_.set(DllConfig, kDllConfig & 0xffff);
        sd_pause(60);
        hc_.clear(DllConfig, 1u << 30);
        hc_.clear(DllConfig, 1u << 29);
        hc_.set(DllConfig, 1u << 30);
        hc_.clear(DllConfig, 1u << 30);
        hc_.clear(DllConfig2, 1u << 21);
        hc_.set(DllConfig, 1u << 16);
        sd_pause(50);
        hc_.set(DllConfig, 1u << 18);
        const bool locked = hc_.wait(DllStatus, 1u << 7, 1u << 7, 200, 2);
        hc_.put(Vendor, vendor);
        if (!locked) sd_log("the delay line does not lock (%08x, %08x)", hc_.get(DllStatus), hc_.get(DllConfig));
        return locked;
    }

    bool choosePhase(uint8_t phase)
    {
        constexpr uint8_t kGrey[] = {0, 1, 3, 2, 6, 7, 5, 4, 0xc, 0xd, 0xf, 0xe, 0xa, 0xb, 9, 8};
        hc_.change(DllConfig, 1u << 17 | 1u << 18, 1u << 19);                       // the hand sets it, output off
        if (!hc_.wait(DllConfig, 1u << 18, 0, 50, 1)) return false;
        hc_.change(DllConfig, 0xfu << 20, uint32_t(kGrey[phase & 15]) << 20);
        hc_.set(DllConfig, 1u << 18);
        if (!hc_.wait(DllConfig, 1u << 18, 1u << 18, 50, 1)) return false;
        hc_.set(DllConfig, 1u << 17);
        hc_.clear(DllConfig, 1u << 19);
        phase_ = phase;
        return true;
    }

public:
    static constexpr uint32_t kReadUs = 1000000, kWriteUs = 3000000;                // without any progress
    Pool pool;
    bool wideList = false;                              // descriptors with 64-bit addresses

    Host(Clocks &clocks, Pins &pins, Requests &requests) : clocks_(clocks), pins_(pins), requests_(requests) {}

    bool open() {return hc_.open(kHostPa, kHostBytes);}
    bool up() const {return up_;}
    bool lowSignals() const {return low_;}
    uint32_t hz() const {return clocks_.hz;}
    unsigned rateIndex() const {return rate_;}
    uint32_t events() const {return lastEvents_;}
    bool knows64() const {return ld32(hc_.va + Abilities) & 1u << 28;}

    // Clocks, controller and card supply on, 400 kHz, one data line. Whatever fails is undone.
    bool on()
    {
        if (up_) return true;
        if (!looked_) {                                   // whatever a boot stage left behind: the card starts from no power
            railsOk_ = false;
            if (!rails(false, false)) {
                sd_log("the slot's rails cannot be switched");
                return false;
            }
            sd_pause(100000);
        }
        pins_.pads(true);
        if (!clocks_.on()) {
            pins_.pads(false);
            return false;
        }
        const uint32_t version = hc_.get(CoreVersion);
        const bool known = (version >> 28) == 1 && (version & 0xff) >= 0x42;
        if (!looked_) {
            sd_log("controller %08x, host version %04x, abilities %08x %08x", version, ld16(hc_.va + Version), hc_.get(Abilities),
                   hc_.get(Abilities + 4));
            looked_ = true;
        }
        low_ = wide_ = fast_ = tuned_ = dozing_ = false;
        rate_ = 0;
        up_ = known && reset(ResetAll);
        if (up_) {
            hc_.put(Vendor, 0xa9c);                     // the value after power-on
            hc_.clear(Vendor3, 1u << 10 | 1u << 3);
            hc_.put(VendorAbilities, hc_.get(Abilities) | 1u << 25 | 1u << 18);     // 3.0 V, which it can but does not say
            hc_.put(PowerMask, PowerEvents);
            (void)answerPower(0);
            hc_.put(SignalsOn, 0);
            hc_.put(EventsOn, AllEvents);
            st8(hc_.va + Timeout, 0xe);
            st8(hc_.va + Control, 0);
            st16(hc_.va + Control2, 0);
            hc_.set(DllConfig, 1u << 30);
            hc_.set(DllConfig, 1u << 29);               // the delay line rests
            st8(hc_.va + PowerControl, 6u << 1 | 1u);
            if (!(answerPower(BusOn) & BusOn)) {
                sd_log("the controller does not ask for power (%08x): set all the same", hc_.get(PowerStatus));
                hc_.put(PowerAnswer, rails(true, false) ? 1u : 2u);
            }
            up_ = railsOn_ && railsOk_;
            if (!up_) sd_log("the slot gets no power");
            sd_pause(10000);
            up_ = up_ && clock(0);
        } else {
            sd_log("the controller is not as expected (%08x)", version);
        }
        if (!up_) {
            up_ = true;
            off();
        }
        return up_;
    }

    void off()
    {
        if (!up_) return;
        if (clocks_.running()) {
            st16(hc_.va + ClockControl, 0);
            (void)reset(ResetCommand | ResetData);
            st8(hc_.va + PowerControl, 0);
            (void)answerPower(BusOff);
            st16(hc_.va + Control2, 0);
        }
        (void)rails(false, false);
        pins_.pads(false);
        clocks_.off();
        up_ = low_ = false;
    }

    // Stops the card's clock, sets the source, starts it again.
    bool clock(unsigned index)
    {
        st16(hc_.va + ClockControl, 0);
        hc_.change(Vendor, 3u << 8 | 1u << 18 | 7u << 19, 2u << 8);                 // the plain clock; the mode comes from Control2
        const bool taken = clocks_.rate(index);
        if (clocks_.hz <= 100000000) {                  // the feedback clock does without delay line and tuning; mode field 0
            st16(hc_.va + Control2, uint16_t(ld16(hc_.va + Control2) & ~7u));
            hc_.set(DllConfig, 1u << 30);
            hc_.set(DllConfig, 1u << 29);
            tuned_ = false;
        } else {
            st16(hc_.va + Control2, uint16_t((ld16(hc_.va + Control2) & ~7u) | 3u));
        }
        st16(hc_.va + ClockControl, 1);
        Patience patience(20000);
        while (!(ld16(hc_.va + ClockControl) & 2u)) {
            if (patience.step()) continue;
            sd_log("the controller's clock does not settle (%04x)", ld16(hc_.va + ClockControl));
            return false;
        }
        st16(hc_.va + ClockControl, 5);
        sd_pause(clocks_.hz < 1000000 ? 1000 : 50);
        rate_ = index;
        return taken;
    }
    void doze()                                         // an idle card needs no clock; the next command starts it again
    {
        if (!up_ || dozing_ || tuned_) return;
        st16(hc_.va + ClockControl, 1);
        dozing_ = true;
    }

    void bus(bool wide, bool fast)
    {
        wide_ = wide;
        fast_ = fast;
        st8(hc_.va + Control, uint8_t((wide ? 2u : 0) | (fast ? 4u : 0)));
    }

    bool busy() const {return !(hc_.get(State) & 1u << 20);}

    // After the card's yes to CMD11: 1.8 V on the signal lines. The card holds the data lines low until it has switched as well.
    bool lower()
    {
        st16(hc_.va + ClockControl, 1);
        sd_pause(100);
        if (!busy()) {
            sd_log("the card does not get ready for 1.8 V (%08x)", hc_.get(State));
            return false;
        }
        st16(hc_.va + Control2, uint16_t(ld16(hc_.va + Control2) | 8u));
        if (!(answerPower(SignalToLow) & SignalToLow)) {
            const bool ok = rails(true, true);
            hc_.put(PowerAnswer, ok ? 4u : 8u);
            hc_.set(Vendor, 1u << 15 | 1u << 16);
        }
        if (!railsOk_) return false;
        low_ = true;
        sd_pause(10000);                                // at least 5 ms
        if (!(ld16(hc_.va + Control2) & 8u)) return false;
        st16(hc_.va + ClockControl, 5);
        sd_pause(2000);                                 // at least 1 ms
        if (!busy()) return true;
        sd_log("the card does not come up at 1.8 V (%08x)", hc_.get(State));
        return false;
    }

    // One command, with its data if any. A stop command (CMD12) may be sent while the data lines are busy.
    Sd run(Command &command, const Data *data = nullptr)
    {
        if (!up_) return Sd::Power;
        if (dozing_) {
            st16(hc_.va + ClockControl, 5);
            sd_pause(10);
            dozing_ = false;
        }
        const bool stop = command.index == 12;
        Patience free(10000);
        while (hc_.get(State) & (stop || command.kind == Reply::None ? 1u : (data || command.kind == Reply::R1b) ? 3u : 1u)) {
            if (free.step()) continue;
            recover();
            return Sd::Stuck;
        }
        hc_.put(Events, 0xffffffff);
        uint32_t mode = 0;
        if (data) {
            mode = (data->dma ? 1u : 0) | (data->write ? 0 : 1u << 4) | (data->blocks > 1 ? 1u << 5 | 1u << 1 : 0);
            uint32_t control = (wide_ ? 2u : 0) | (fast_ ? 4u : 0);
            if (data->dma) {
                build(*data);
                sd_care(data->at, data->blocks * data->blockBytes);
                control |= wideList ? kAdma64 : kAdma32;
                hc_.put(AdmaAddress, pool.listAddress);
                hc_.put(AdmaAddress + 4, 0);
            }
            st8(hc_.va + Control, uint8_t(control));
            hc_.put(BlockSize, 7u << 12 | data->blockBytes | data->blocks << 16);
        }
        if (tuned_ && data) {                           // the delay follows the card during reads, not while the phases are tried
            const bool follow = !data->write && command.index != 19;
            hc_.change(DllConfig, 1u << 17 | 1u << 19, follow ? 1u << 17 : 1u << 19);
        }
        constexpr uint8_t kKinds[] = {0x00, 0x1a, 0x1b, 0x09, 0x02, 0x1a, 0x1a};    // length, checksum and index checks
        hc_.put(Argument, command.argument);
        st16(hc_.va + Transfer, uint16_t(mode));
        st16(hc_.va + CommandReg, uint16_t(command.index << 8 | (data ? 1u << 5 : 0) | kKinds[unsigned(command.kind)]));

        Sd why = await(CommandDone, 200000, false);
        if (why == Sd::Ok) {
            if (command.kind == Reply::R2) {            // the controller drops the checksum byte
                uint32_t raw[4];
                for (unsigned i = 0; i < 4; ++i) raw[i] = hc_.get(Answer + 4 * i);
                for (unsigned i = 0; i < 4; ++i) command.reply[i] = raw[3 - i] << 8 | (i < 3 ? raw[2 - i] >> 24 : 0);
            } else if (command.kind != Reply::None) {
                command.reply[0] = hc_.get(Answer);
            }
            if (data) {
                if (!data->dma) why = port(*data);
                if (why == Sd::Ok) why = await(DataDone, data->write ? kWriteUs : kReadUs, data->dma);
                if (why == Sd::Stuck) why = Sd::NoData;
                if (data->dma && !data->write) sd_care(data->at, data->blocks * data->blockBytes);
            } else if (command.kind == Reply::R1b) {    // "transfer complete" when the card lets go of the data line
                why = await(DataDone, kWriteUs, false);
                if (why == Sd::Stuck && !busy()) why = Sd::Ok;
            }
        }
        if (why != Sd::Ok) {
            if (why == Sd::Dma) sd_log("DMA error %02x at %08x", hc_.get(AdmaError) & 0xff, hc_.get(AdmaAddress));
            recover();
            if (pins_.gone()) why = Sd::Gone;           // whatever it looked like
        }
        if (command.kind == Reply::None || command.kind == Reply::R3 || command.kind == Reply::R2) sd_pause(10);   // before a checked answer
        return why;
    }

    bool recover()                                      // both halves of the controller to idle, whatever went on
    {
        const bool ok = reset(ResetCommand | ResetData);
        hc_.put(Events, 0xffffffff);
        return ok;
    }

    // Tries all 16 phases with the card's test pattern and settles in the longest run of good ones, three quarters in.
    template <class Try> bool tune(Try good)
    {
        for (unsigned attempt = 0; attempt < 3; ++attempt) {
            tuned_ = false;
            if (!delayLine()) return false;
            tuned_ = true;
            uint32_t mask = 0;
            for (uint8_t phase = 0; phase < 16; ++phase) {
                if (!choosePhase(phase)) return false;
                if (good()) mask |= 1u << phase;
                if (pins_.gone()) return false;
            }
            unsigned best = 0, start = 0;
            for (unsigned from = 0; from < 16; ++from) {
                unsigned length = 0;
                while (length < 16 && (mask >> ((from + length) & 15) & 1u)) ++length;
                if (length > best) {
                    best = length;
                    start = from;
                }
            }
            if (mask == 0xffff) continue;               // all good says that nothing was measured
            const uint8_t chosen = uint8_t((start + best * 3 / 4) & 15);
            sd_log("phases that work: %04x, chosen %u", mask, chosen);
            if (best < 3) return false;
            return delayLine() && choosePhase(chosen);
        }
        sd_log("every phase works: nothing was measured");
        return false;
    }
};

}  // namespace

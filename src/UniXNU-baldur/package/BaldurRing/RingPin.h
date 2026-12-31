// SPDX-License-Identifier: BSD-2-Clause-Patent
// The pin of the PMIC that holds the chip in reset: raised before the ring lights up, put back as it was found when the ring is dark.
//
// Only this one block, only five of its registers, and in each of them only two values: the one that the tablet's device tree asks for, and the one
// that was there at the start. RingHw.h says what the values mean. Every write is read back.
// Raising: supply and strength, then the level, then the pin becomes an output, so it never drives a level that is not meant. The pull goes last: what
// holds the chip in reset lets go only when the pin itself has taken over. Putting back starts with the level, so the pin goes low before all else.
//
// Bus: find(), openOwn(), read(), write(), last: package/BaldurTorch/TorchSpmi.h.
#pragma once
#include "RingChip.h"
#include "RingHw.h"

namespace baldur_ring {

enum : int {kPinDead = -5, kPinKept = -85, kPinStrange = -17};     // the PMIC refused; a value did not read back; not as it was found

template <typename Bus>
class ResetPin {
    static constexpr PinReg kUp[] = {PinSupply, PinStrength, PinOut, PinMode, PinPull}, kDown[] = {PinOut, PinPull, PinMode, PinStrength, PinSupply};
    static constexpr unsigned kTries = 3;

    Bus &bus_;
    Pin found_;
    bool known_ = false, ours_ = false, open_ = false, up_ = false;
    uint32_t touched_ = 0;                              // registers that may differ from what was found, one bit each

    static constexpr uint32_t bit(PinReg reg) {return 1u << (reg - PinMode);}
    bool over() const {return late && late();}

    int set(PinReg reg, uint8_t value)
    {
        if (value != pinWanted(reg) && value != found_.at(reg)) return kRefused;
        if (over()) return kLate;
        touched_ |= bit(reg);                           // before the write: an error does not say that nothing happened
        const bool sent = bus_.write(reg, value);
        if (over()) return kLate;
        uint8_t now = 0;
        const bool seen = bus_.read(reg, &now);
        failedAt = reg, says = now;
        if (!sent || !seen) return kPinDead;
        return now == value ? 0 : kPinKept;
    }

public:
    bool (*asked)() = nullptr;                          // the ring has to go dark: the pin is not raised any further
    bool (*late)() = nullptr;                           // the time for work on the PMIC is over
    uint8_t failedAt = 0, says = 0;                     // for the log, after an error

    constexpr explicit ResetPin(Bus &bus) : bus_(bus) {}

    const Pin &found() const {return found_;}
    bool known() const {return known_;}
    bool ours() const {return ours_;}
    // Not as found, or not known to be.
    bool raised() const {return touched_ != 0;}
    // All the way: the chip has been let go.
    bool up() const {return up_;}
    // The level is the one that was found, whatever the other registers say: the pin does not hold the chip awake.
    bool low() const {return !(touched_ & bit(PinOut));}
    bool mayRaise() const {return known_ && ours_ && found_.holdsReset();}

    bool read(Pin *p)
    {
        return bus_.read(PinType, &p->type) && bus_.read(PinSubtype, &p->subtype) && bus_.read(PinStatus, &p->status) && bus_.read(PinMode, &p->mode) &&
               bus_.read(PinSupply, &p->supply) && bus_.read(PinPull, &p->pull) && bus_.read(PinOut, &p->out) && bus_.read(PinStrength, &p->strength) &&
               bus_.read(PinEnable, &p->enable);
    }
    // At the start: nothing is written.
    bool look() {return known_ = bus_.find(&ours_) && read(&found_);}

    // After an error the pin is back as found, or raised() says that it is not.
    int raise()
    {
        if (!mayRaise()) return kPinStrange;
        if (over()) return kLate;
        if (!open_ && !(open_ = bus_.openOwn())) return kPinDead;
        Pin now;
        if (!read(&now)) return kPinDead;
        if (!now.sameSettings(found_)) return kPinStrange;      // somebody else has been here
        int error = 0;
        for (const PinReg reg : kUp)
            if ((error = asked && asked() ? int(kStopped) : set(reg, uint8_t(pinWanted(reg))))) break;
        if (error) {
            const uint8_t at = failedAt, said = says;
            (void)restore();
            failedAt = at, says = said;
        }
        up_ = !error;
        return error;
    }
    int restore()
    {
        up_ = false;
        int error = 0;
        for (const PinReg reg : kDown) {
            if (!(touched_ & bit(reg))) continue;
            int now = 0;
            for (unsigned i = 0; i < kTries; ++i) {
                now = set(reg, uint8_t(found_.at(reg)));
                if (!now || now == kLate) break;
            }
            if (!now) touched_ &= ~bit(reg);
            else if (!error) error = now;               // the others all the same: as an input the pin does not hold the chip awake either
            if (now == kLate) return kLate;
        }
        return error;
    }
};

}  // namespace baldur_ring

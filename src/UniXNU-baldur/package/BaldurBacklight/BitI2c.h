// SPDX-License-Identifier: BSD-2-Clause-Patent
// A software I2C master on two open-drain lines, for single-byte registers at about 100 kHz. Written for this driver from the I2C
// specification (UM10204); no kernel headers, so tests/backlight_host.cpp runs it against a model of the chip.
//
// Lines provides: void sda(bool released), void scl(bool released), bool sda(), bool scl() (the levels on the wires), void wait(unsigned us).
// Every wait is bounded. Whatever happens, both lines are released at the end of a transfer.
//
// A released line rises only as fast as its pull-up allows, and nobody measured the pull-ups of this board. So no clock pulse starts before
// the data line was seen high when it has to be: otherwise the chip could take a 1 for a 0 and a write would reach another register. A bit
// from the chip has to be the same at both ends of its clock pulse: a line that rises within the pulse is a stop condition for the chip,
// and the rest of the byte would read as ones.
#ifndef BALDUR_BIT_I2C_H
#define BALDUR_BIT_I2C_H
#include <stdint.h>

namespace baldur_i2c {

enum : int {kOk = 0, kNoAnswer = -6, kBusStuck = -16, kUnsteady = -84, kClockHeld = -110};

template <typename Lines>
class Master {
public:
    explicit Master(Lines &lines, unsigned halfPeriodUs = 5) : l(lines), half(halfPeriodUs) {}

    int write(uint8_t address, uint8_t reg, uint8_t value)
    {
        int result = start();
        if (!result) result = send(static_cast<uint8_t>(address << 1));
        if (!result) result = send(reg);
        if (!result) result = send(value);
        return finish(result);
    }
    int read(uint8_t address, uint8_t reg, uint8_t *value)
    {
        uint8_t data = 0;
        int result = start();
        if (!result) result = send(static_cast<uint8_t>(address << 1));
        if (!result) result = send(reg);
        if (!result) result = restart();
        if (!result) result = send(static_cast<uint8_t>(address << 1 | 1));
        for (unsigned i = 0; i < 8 && !result; ++i) {
            bool bit = false;
            result = in(&bit);
            data = static_cast<uint8_t>(data << 1 | (bit ? 1 : 0));
        }
        if (!result) result = out(true);                                // not acknowledged: this was the last byte
        result = finish(result);
        if (!result) *value = data;
        return result;
    }

private:
    static constexpr unsigned kHeldUs = 2000, kRiseUs = 50, kHoldUs = 1;
    Lines &l;
    const unsigned half;

    int raise()                                                         // a slave may hold the clock down for a while
    {
        l.scl(true);
        for (unsigned waited = 0; !l.scl(); ++waited) {
            if (waited >= kHeldUs) return kClockHeld;
            l.wait(1);
        }
        return kOk;
    }
    int release()
    {
        l.sda(true);
        for (unsigned waited = 0; !l.sda(); ++waited) {
            if (waited >= kRiseUs) return kBusStuck;
            l.wait(1);
        }
        return kOk;
    }
    void fall()
    {
        l.scl(false);
        l.wait(kHoldUs);                                                // the data line changes only after the clock is really low
    }
    int start()
    {
        int result = raise();
        int data = result ? kOk : release();
        l.wait(half);
        for (unsigned i = 0; i < 9 && !result && data; ++i) {           // a slave stopped in the middle of a byte lets go within nine clocks
            fall();
            l.wait(half);
            result = raise();
            data = result ? kOk : release();
            l.wait(half);
        }
        if (result || data) return result ? result : data;
        return begin();
    }
    int restart()
    {
        int result = release();
        l.wait(half);
        if (!result) result = raise();
        if (result) return result;
        l.wait(half);
        return begin();
    }
    int begin()                                                         // data falls while the clock is high
    {
        l.sda(false);
        l.wait(half);
        fall();
        l.wait(half);
        return kOk;
    }
    int finish(int result)                                              // stop condition; an earlier error is kept
    {
        fall();
        l.sda(false);
        l.wait(half);
        const int raised = raise();
        l.wait(half);
        const int released = release();
        l.wait(half);
        return result ? result : raised ? raised : released;
    }
    int out(bool bit)
    {
        int result = kOk;
        if (bit) result = release();
        else l.sda(false);
        l.wait(half);
        if (!result) result = raise();
        if (result) return result;
        l.wait(half);
        const bool wire = l.sda();
        fall();
        return bit && !wire ? kBusStuck : kOk;                          // somebody else pulls the line: this byte is not ours any more
    }
    int in(bool *bit)
    {
        l.sda(true);
        l.wait(half);
        const int result = raise();
        if (result) return result;
        const bool early = l.sda();
        l.wait(half);
        *bit = l.sda();
        fall();
        return early == *bit ? kOk : kUnsteady;
    }
    int send(uint8_t byte)
    {
        int result = kOk;
        for (unsigned i = 0; i < 8 && !result; ++i) result = out((byte >> (7 - i)) & 1);
        bool refused = true;
        if (!result) result = in(&refused);
        return result ? result : refused ? kNoAnswer : kOk;
    }
};

}  // namespace baldur_i2c
#endif

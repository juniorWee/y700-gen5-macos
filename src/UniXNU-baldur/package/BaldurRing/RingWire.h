// SPDX-License-Identifier: BSD-2-Clause-Patent
// The ring's wire: i2c@a94000, GPIO 52 (data) and 53 (clock). Its serial engine is one that Android shares with other processors and that nobody
// drives under macOS; package/BaldurDp moves the two pins by software (BitI2c.h) to turn the side-band switch at 0x43, which is proven on this
// tablet. This does the same with the same steps, under the lock both share (baldur_side_bus_take, package/BaldurDrivers). The USB repeater
// (0x4f) is on this bus too; nobody of ours talks to it.
// No engine, clock or interrupt is touched. The pins get their old configuration back after every eight register writes: about 3 ms
// in the tests' model, and at most a few more if the chip holds the clock. longestUs says what it was on the tablet.
#pragma once
#include "BitI2c.h"
#include "RingChip.h"
#include "TorchSpmi.h"
#include <kern/clock.h>

extern "C" bool baldur_side_bus_take(unsigned ms);
extern "C" void baldur_side_bus_give(void);

namespace baldur_ring {

enum : int {kNoWindow = -12, kBusy = -16};

class RingWire {
    static constexpr uint64_t kPins = 0x0f100000;       // one page for each pin, as in package/BaldurDp/BaldurDpBoard.h
    static constexpr uint32_t kPinStride = 0x1000;
    static constexpr unsigned kDataPin = 52, kClockPin = 53, kHalfUs = 5, kTries = 40, kQuietLooks = 30;
    // Register 0: pull in bits 0 and 1, function in 2 to 5, output driver in 9. Register 4: level in bit 0, output in bit 1.
    static constexpr uint32_t kPullUp = 3, kPullAndFunction = 0x3f, kDriver = 1u << 9;

    baldur_torch::Window page_[2];
    uint32_t config_[2] = {}, output_[2] = {};
    uint64_t taken_ = 0;

    static uint64_t nowUs()
    {
        uint64_t ns = 0;
        absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
        return ns / 1000;
    }
    bool over() const {return late && late();}

    uint32_t released(unsigned i) const {return (config_[i] & ~(kPullAndFunction | kDriver)) | kPullUp;}
    void drive(unsigned i, bool high) {page_[i].put(0, released(i) | (high ? 0 : kDriver));}
    bool level(unsigned i) const {return page_[i].get(4) & 1;}

    bool quiet() const
    {
        for (unsigned i = 0; i < kQuietLooks; ++i) {
            if (!level(0) || !level(1)) return false;
            IODelay(10);
        }
        return true;
    }
    // The bus is ours and the pins are taken, or it is kBusy after about a second at most. While the ring has to go dark late() alone says when.
    int begin()
    {
        for (unsigned tries = 0; tries < kTries || (late && stop()); ++tries) {
            if (over()) return kLate;
            if (!baldur_side_bus_take(20)) continue;
            taken_ = nowUs();
            if (over()) {
                baldur_side_bus_give();
                return kLate;
            }
            if (quiet()) {
                for (unsigned i = 0; i < 2; ++i) {
                    config_[i] = page_[i].get(0);
                    output_[i] = page_[i].get(4);
                    page_[i].put(0, released(i));
                    page_[i].put(4, 0);
                }
                IODelay(20);
                return 0;
            }
            baldur_side_bus_give();
            IOSleep(5);
        }
        return kBusy;
    }
    void end()
    {
        for (unsigned i = 0; i < 2; ++i) {
            page_[i].put(0, released(i));
            page_[i].put(4, output_[i] & 2);
            page_[i].put(0, config_[i]);
        }
        const uint64_t us = nowUs() - taken_;
        baldur_side_bus_give();
        if (us > longestUs) longestUs = uint32_t(us);
    }

public:
    bool (*asked)() = nullptr;                          // see stop()
    bool (*late)() = nullptr;                           // the time for work on the bus is over: kLate, and nothing is sent
    uint32_t longestUs = 0;                             // for which the lock was held

    // For baldur_i2c::Master.
    void sda(bool high) {drive(0, high);}
    void scl(bool high) {drive(1, high);}
    bool sda() {return level(0);}
    bool scl() {return level(1);}
    void wait(unsigned us) {IODelay(us);}

    bool open() {return page_[0].open(kPins + kDataPin * uint64_t(kPinStride), kPinStride) && page_[1].open(kPins + kClockPin * uint64_t(kPinStride), kPinStride);}

    // For Chip.
    int write(const Pair *pairs, unsigned count)
    {
        int error = begin();
        if (error) return error;
        baldur_i2c::Master<RingWire> bus(*this, kHalfUs);
        for (unsigned i = 0; i < count && !error; ++i) error = over() ? int(kLate) : bus.write(kAddress, pairs[i].reg, pairs[i].value);
        end();
        IOSleep(1);                                     // for whoever waits for the bus or this processor
        return error;
    }
    int read(uint8_t reg, uint8_t *value)
    {
        int error = begin();
        if (error) return error;
        baldur_i2c::Master<RingWire> bus(*this, kHalfUs);
        error = bus.read(kAddress, reg, value);
        end();
        return error;
    }
    void pause(unsigned us)
    {
        if (us < 1000) IODelay(us);
        else IOSleep((us + 999) / 1000);
    }
    bool stop() const {return asked && asked();}
};

}  // namespace baldur_ring

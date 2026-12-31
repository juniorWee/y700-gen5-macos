// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// The switch between the connector's two side-band pins and the AUX channel (FSA4480). Register values and order: Linux fsa4480.c (facts).
// The bus belongs to a serial engine that Android shares with other processors; nobody drives it under macOS. So the two pins are moved by
// software for the length of one operation (package/BaldurBacklight/BitI2c.h) and get their old configuration back, as the backlight driver does.
#include "BaldurDpBoard.h"
#include "BaldurDpIo.h"
#include "BitI2c.h"

extern "C" bool baldur_side_bus_take(unsigned ms);                  // package/BaldurDrivers: the light ring's driver moves the same two pins
extern "C" void baldur_side_bus_give(void);

namespace {

struct SidebandSwitch {
    Window page[2];                                                 // data, clock
    uint32_t config[2], output[2];
    uint8_t foundEnable, foundSelect;
    bool changed;

    bool open() {return page[0].open(kPins + kSwitchData * kPinStride, kPinStride) && page[1].open(kPins + kSwitchClock * kPinStride, kPinStride);}

    // For baldur_i2c::Master. Register 0: pull in bits 0-1, function in 2-5, output enable in 9; register 4: level in bit 0, output in bit 1.
    static constexpr uint32_t kPullUp = 3, kPullAndFunction = 0x3f, kOutputEnable = 1u << 9;
    uint32_t released(unsigned i) const {return (config[i] & ~(kPullAndFunction | kOutputEnable)) | kPullUp;}
    void drive(unsigned i, bool high) {page[i].put(0, released(i) | (high ? 0 : kOutputEnable));}
    void sda(bool high) {drive(0, high);}
    void scl(bool high) {drive(1, high);}
    bool sda() {return page[0].get(4) & 1;}
    bool scl() {return page[1].get(4) & 1;}
    void wait(unsigned us) {dp_pause(us);}

    // Not while somebody else talks: both lines high for a while.
    bool quiet() {
        for (unsigned i = 0; i < 100; ++i) {
            if (!(page[0].get(4) & 1) || !(page[1].get(4) & 1)) return false;
            dp_pause(10);
        }
        return true;
    }
    void take()
    {
        for (unsigned i = 0; i < 2; ++i) {
            config[i] = page[i].get(0);
            output[i] = page[i].get(4);
            page[i].put(0, released(i));
            page[i].put(4, 0);
        }
        dp_pause(20);
    }
    void giveBack()
    {
        for (unsigned i = 0; i < 2; ++i) {
            page[i].put(0, released(i));
            page[i].put(4, output[i] & 2);
            page[i].put(0, config[i]);
        }
    }

    // Turns the switch and reads it back.
    bool turn(uint8_t enable, uint8_t select, bool remember)
    {
        for (unsigned tries = 0; tries < 3; ++tries) {
            if (!baldur_side_bus_take(100)) {                       // the ring's driver lets go after a few milliseconds
                dp_log("side-band switch: the ring's driver does not let go of its bus");
                continue;
            }
            if (!quiet()) {
                dp_log("side-band switch: its bus is not idle (levels %u %u)", page[0].get(4) & 1, page[1].get(4) & 1);
                baldur_side_bus_give();
                dp_pause(5000);
                continue;
            }
            take();
            baldur_i2c::Master<SidebandSwitch> bus(*this, tries ? 20 : 5);
            uint8_t id = 0, was = 0, wasSelect = 0, now = 0, nowSelect = 0, status = 0;
            int rc = bus.read(kSwitchAddress, kSwitchId, &id);
            if (!rc) rc = bus.read(kSwitchAddress, kSwitchEnable, &was);
            if (!rc) rc = bus.read(kSwitchAddress, kSwitchSelect, &wasSelect);
            if (!rc && remember && !changed) foundEnable = was, foundSelect = wasSelect;
            if (!rc && (was & kSwitchSideband)) {                   // the side-band switches open before they are pointed elsewhere
                changed = true;
                rc = bus.write(kSwitchAddress, kSwitchEnable, uint8_t(was & ~kSwitchSideband));
                dp_pause(35);
            }
            if (!rc) changed = true, rc = bus.write(kSwitchAddress, kSwitchSelect, select);
            if (!rc) rc = bus.write(kSwitchAddress, kSwitchEnable, enable);
            dp_pause(15);
            if (!rc) rc = bus.read(kSwitchAddress, kSwitchEnable, &now);
            if (!rc) rc = bus.read(kSwitchAddress, kSwitchSelect, &nowSelect);
            if (!rc) (void)bus.read(kSwitchAddress, kSwitchStatus, &status);
            giveBack();
            baldur_side_bus_give();
            dp_log("side-band switch: id %02x, enable %02x -> %02x, select %02x -> %02x, status %02x%s", id, was, now, wasSelect, nowSelect, status,
                   rc ? " FAILED" : "");
            if (!rc && now == enable && nowSelect == select) return true;
            dp_log("side-band switch: try %u, result %d", tries + 1, rc);
        }
        return false;
    }
    bool toDisplay(bool reversed) {return turn(kSwitchDp, reversed ? kSelectReversed : kSelectNormal, true);}
    void back()
    {
        if (changed && turn(foundEnable, foundSelect, false)) changed = false;
    }
};

}  // namespace

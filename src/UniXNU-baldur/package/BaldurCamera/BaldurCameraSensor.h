// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// A sensor: power, who it is, its register tables, exposure, test pattern, stream; and the rear camera's lens.
// The register tables are not in this file: scripts/build-baldur-camera.py takes them at build time from the owner's copy of the Linux
// drivers for exactly these two sensors. The order of the steps is those drivers' (gc08a8.c, s5kjns.c, dw9719.c).
#include "BaldurCameraBus.h"
#include "BaldurCameraPower.h"

namespace {

struct RegisterTable {
    const uint16_t (*row)[2];                                       // register, value
    uint32_t rows;
    uint16_t waitMs;                                                // afterwards
};
struct SensorTables {RegisterTable part[3];};

class Sensor {
    const Board *board_ = nullptr;
    unsigned camera_ = 0;
    Bus bus_[kBaldurCameraCount] = {};
    Pad reset_ = {}, clock_ = {};
    uint8_t powered_ = 0;                                           // rails switched on, by number
    bool ticking_ = false, touched_ = false, streams_ = false, lens_ = false;
    uint16_t lensAt_ = 0;

    bool put(uint16_t reg, uint32_t value) const {return bus_[camera_].write(board_->address, reg, value, board_->valueBytes);}
    bool failed(const char *what) const
    {
        camera_log("%s: %s", board_->name, what);
        return false;
    }
    bool lensPut(uint8_t reg, uint8_t value) const {return bus_[camera_].write(board_->lensAddress, -1, uint32_t(reg) << 8 | value, 2);}

public:
    bool isOn() const {return touched_;}

    // Look only: what the PMIC says now.
    void look(unsigned camera, const Rails &rails, const char *when) const
    {
        const Board &b = kCameras[camera];
        for (const Supply *s : b.rails) if (s) (void)rails.look(*s, when);
        (void)Pad{b.resetPin, false, 0, 0, 0, 0}.look(rails.pmic, "reset", when);
        (void)Pad{b.clockPin, false, 0, 0, 0, 0}.look(rails.pmic, "clock", when);
    }

    bool powerOn(unsigned camera, Rails &rails)
    {
        camera_ = camera;
        board_ = &kCameras[camera];
        const Board &b = *board_;
        reset_ = {b.resetPin, false, 0, 0, 0, 0};
        clock_ = {b.clockPin, false, 0, 0, 0, 0};
        powered_ = 0;
        touched_ = true;
        if (!reset_.take(rails.pmic) || !clock_.take(rails.pmic)) return failed("its pins at the PMIC are not free");
        if (!reset_.output(rails.pmic, 0x00)) return failed("its reset cannot be held");
        for (const Step *step = b.power; step->what != StepEnd; ++step) {
            switch (step->what) {
            case StepRail:
                if (!rails.on(*b.rails[step->value])) return failed("a supply is missing");
                powered_ |= uint8_t(1u << step->value);
                break;
            case StepClock:
                ticking_ = true;
                if (!clock_.output(rails.pmic, 3) || !rails.votes.clock(kMasterClock, true)) return failed("no clock");
                break;
            case StepRelease:
                if (!reset_.output(rails.pmic, 0x80)) return failed("its reset cannot be released");
                break;
            default: camera_pause(1000u * step->value); break;
            }
        }
        if (!bus_[camera].take(b)) return failed("its bus pins cannot be reached");
        return true;
    }

    // Any state, any number of times.
    void powerOff(Rails &rails)
    {
        if (!touched_) return;
        bus_[camera_].back();
        if (ticking_) (void)rails.votes.clock(kMasterClock, false);
        if (reset_.taken) (void)reset_.output(rails.pmic, 0x00);
        if (clock_.taken) (void)clock_.output(rails.pmic, 0x00);
        for (unsigned i = 4; i-- > 0;) if (powered_ >> i & 1) rails.off(*board_->rails[i]);
        (void)clock_.back(rails.pmic);
        (void)reset_.back(rails.pmic);
        powered_ = 0;
        ticking_ = touched_ = streams_ = lens_ = false;
    }

    bool identify() const
    {
        const Board &b = *board_;
        uint32_t id = 0;
        for (unsigned attempt = 0; attempt < 3; ++attempt) {
            if (attempt) camera_pause(5000);
            if (!bus_[camera_].read(b.address, b.idRegister, &id, 2)) continue;
            const bool right = id == b.id || (b.idSwapped && id == b.idSwapped);
            if (!right || gCareful) camera_log("%s: register %04x says %04x: %s", b.name, b.idRegister, id, right ? "it is the right sensor" : "NOT THE EXPECTED SENSOR");
            return right;
        }
        bus_[camera_].look(b.name);
        return failed("does not answer on its bus");
    }

    bool prepare(const SensorTables &tables, bool pattern) const
    {
        const Board &b = *board_;
        const uint64_t start = camera_us();
        uint32_t written = 0;
        for (const RegisterTable &table : tables.part) {
            for (uint32_t i = 0; i < table.rows; ++i, ++written) {
                if (put(table.row[i][0], table.row[i][1])) continue;
                camera_log("%s: register %04x (number %u) is refused", b.name, table.row[i][0], written);
                return false;
            }
            if (table.waitMs) camera_pause(1000u * table.waitMs);
        }
        if (!written) return failed("this kernel was built without its register tables");
        bool ok = put(0x0340, b.frameLines);
        if (camera_ == kBaldurCameraFront) {
            ok = ok && put(0x0101, 0) && put(0x008d, pattern ? 0x10 : 0) && put(0x008c, pattern ? 1 : 0);
        } else {
            ok = ok && put(0x020e, 0x0100) && put(0x0600, pattern ? 2 : 0);
        }
        camera_detail("%s: %u registers in %u ms%s", b.name, written, msSince(start), pattern ? ", colour bars" : "");
        return ok || failed("the last registers are refused");
    }

    // Both take effect two frames later. lines: of exposure, gain: 256 is 1x.
    bool expose(uint32_t lines, uint32_t gain) const
    {
        const Board &b = *board_;
        const uint32_t most = b.frameLines - b.exposureSpare;
        uint32_t code = gain * b.gainUnit / 256;
        if (code < b.gainUnit) code = b.gainUnit;
        if (code > b.gainMost) code = b.gainMost;
        lines = lines < 4 ? 4 : lines > most ? most : lines;
        const bool wide = b.valueBytes == 2;                        // the front sensor takes one byte per register, the next one follows
        return (wide ? put(b.exposureRegister, lines) : bus_[camera_].write(b.address, b.exposureRegister, lines, 2)) &&
               (wide ? put(b.gainRegister, code) : bus_[camera_].write(b.address, b.gainRegister, code, 2));
    }

    bool stream()
    {
        streams_ = true;
        const bool ok = camera_ == kBaldurCameraFront ? put(0x0100, 1) : put(0x6028, 0x4000) && put(0x0100, 0x0100);
        return ok || failed("does not start to stream");
    }

    // The sensor finishes its frame first; the caller has closed the way to memory already.
    void quiet()
    {
        if (!streams_) return;
        streams_ = false;
        const bool ok = put(0x0100, 0);
        bool still = false;
        if (camera_ == kBaldurCameraRear) {                         // its frame counter reads ff in standby
            for (unsigned i = 0; ok && i < 20 && !still; ++i) {
                camera_pause(5000);
                uint32_t count = 0;
                still = bus_[camera_].read(board_->address, 0x0005, &count, 1) && count == 0xff;
            }
        } else {
            camera_pause(40000);
            still = true;
        }
        if (!ok || !still) camera_log("%s: %s", board_->name, ok ? "does not say that it stopped" : "the stop is refused");
    }

    // ---- lens: a coil that pulls it from "far" (small numbers) to "near" ------------------------------------------------------------------
    bool lensOn()
    {
        if (!board_->lensAddress) return false;
        lens_ = lensPut(0x02, 0x00);
        camera_pause(200);
        lens_ = lens_ && lensPut(0x02, 0x02);
        camera_pause(200);
        lens_ = lens_ && lensPut(0x06, 0x40) && lensPut(0x07, 0x7c);
        lensAt_ = 0;
        if (!lens_) (void)failed("its lens motor does not answer: fixed focus");
        return lens_;
    }
    bool lensTo(uint16_t position)
    {
        if (!lens_ || position > 1023) return false;
        if (!bus_[camera_].write(board_->lensAddress, -1, 0x030000u | position, 3)) return false;
        lensAt_ = position;
        return true;
    }
    void lensOff()                                                  // let down gently, without the click
    {
        if (!lens_) return;
        while (lensAt_ > 16) {
            if (!lensTo(uint16_t(lensAt_ - (lensAt_ > 256 ? 64 : 16)))) break;
            camera_pause(1000);
        }
        (void)lensPut(0x02, 0x01);
        lens_ = false;
    }
};

}  // namespace

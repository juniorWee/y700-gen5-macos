// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// A sensor's two wire bus, driven by hand on the two pins as GPIOs. The camera's own bus engine (CCI) needs the camera's power domain and
// clocks; this way a sensor can be asked who it is before anything of that is touched. About 250 kHz, open drain, with the pins' strong
// 2.2 kOhm pull-ups, as the device tree sets them (qcom,i2c_pull). Method: UniXNU-iceland, package/camera.
#include "BaldurCameraBoard.h"
#include "BaldurCameraIo.h"

namespace {

class Bus {
    enum : uint32_t {
        PullUp = 3, Function = 0xfu << 2, Drive = 7u << 6, Output = 1u << 9, EgpioPresent = 1u << 11, EgpioOurs = 1u << 12, StrongPull = 1u << 13,
        Level = 1u << 1,
    };
    static constexpr uint32_t kQuarterNs = 1000;
    Window line_[2] = {};                                           // 0 clock, 1 data; per camera the caller has its own Bus
    uint32_t control_[2] = {}, level_[2] = {};                      // as found
    bool taken_ = false;

    static void quarter() {camera_spin(kQuarterNs);}
    void pull(unsigned line, bool low) const
    {
        const uint32_t v = line_[line].get(0);
        line_[line].put(0, low ? v | Output : v & ~uint32_t(Output));
        (void)line_[line].get(0);
    }
    bool high(unsigned line) const {return line_[line].get(4) & 1;}
    bool clockUp() const                                            // a sensor may hold the clock for a while
    {
        pull(0, false);
        for (unsigned i = 0; !high(0); ++i) {
            if (i == 2000) return false;
            quarter();
        }
        quarter();
        return true;
    }
    bool begin() const
    {
        pull(1, false);
        quarter();
        if (!clockUp() || !high(1)) return false;
        pull(1, true);
        quarter();
        pull(0, true);
        quarter();
        return true;
    }
    void end() const
    {
        pull(1, true);
        quarter();
        (void)clockUp();
        pull(1, false);
        quarter();
    }
    bool out(uint8_t byte) const                                    // true: acknowledged
    {
        for (int bit = 7; bit >= 0; --bit) {
            pull(1, !((byte >> bit) & 1));
            quarter();
            if (!clockUp()) return false;
            pull(0, true);
            quarter();
        }
        pull(1, false);
        quarter();
        if (!clockUp()) return false;
        const bool acknowledged = !high(1);
        pull(0, true);
        quarter();
        return acknowledged;
    }
    bool in(bool more, uint8_t *byte) const
    {
        uint8_t v = 0;
        pull(1, false);
        for (unsigned bit = 0; bit < 8; ++bit) {
            quarter();
            if (!clockUp()) return false;
            v = uint8_t(v << 1 | high(1));
            pull(0, true);
        }
        quarter();
        pull(1, more);
        quarter();
        const bool ok = clockUp();
        pull(0, true);
        quarter();
        pull(1, false);
        *byte = v;
        return ok;
    }

public:
    bool take(const Board &b)
    {
        if (taken_) return true;
        const uint32_t pins[2] = {b.scl, b.sda};
        for (unsigned i = 0; i < 2; ++i) if (!line_[i].open(kTlmmPa + 0x1000ull * pins[i], 0x1000)) return false;
        for (unsigned i = 0; i < 2; ++i) {
            control_[i] = line_[i].get(0);
            level_[i] = line_[i].get(4) & Level;
            line_[i].put(4, 0);                                     // when driven, then low
            const uint32_t v = (control_[i] & ~(3u | Function | Drive | Output)) | PullUp | StrongPull;
            line_[i].put(0, control_[i] & EgpioPresent ? v | EgpioOurs : v);
        }
        taken_ = true;
        return true;
    }
    void back()
    {
        if (!taken_) return;
        for (unsigned i = 0; i < 2; ++i) {
            line_[i].put(0, control_[i]);
            line_[i].put(4, level_[i]);
        }
        taken_ = false;
    }
    void look(const char *when) const
    {
        if (taken_) camera_log("%s: bus clock %s (%08x), data %s (%08x)", when, high(0) ? "high" : "LOW", line_[0].get(0), high(1) ? "high" : "LOW", line_[1].get(0));
    }

    // value: the last `bytes` bytes of it, the highest first. With reg < 0 the register address is left out (8 bit devices put it in value).
    bool write(uint8_t address, int reg, uint32_t value, unsigned bytes) const
    {
        for (unsigned attempt = 0; attempt < 2; ++attempt) {
            bool ok = begin() && out(uint8_t(address << 1)) && (reg < 0 || (out(uint8_t(reg >> 8)) && out(uint8_t(reg))));
            for (unsigned i = bytes; ok && i-- > 0;) ok = out(uint8_t(value >> (8 * i)));
            end();
            if (ok) return true;
        }
        return false;
    }
    bool read(uint8_t address, uint16_t reg, uint32_t *value, unsigned bytes) const
    {
        for (unsigned attempt = 0; attempt < 2; ++attempt) {
            uint32_t v = 0;
            bool ok = begin() && out(uint8_t(address << 1)) && out(uint8_t(reg >> 8)) && out(uint8_t(reg)) && begin() && out(uint8_t(address << 1 | 1));
            for (unsigned i = 0; ok && i < bytes; ++i) {
                uint8_t byte = 0;
                ok = in(i + 1 < bytes, &byte);
                v = v << 8 | byte;
            }
            end();
            if (ok) {
                *value = v;
                return true;
            }
        }
        return false;
    }
};

}  // namespace

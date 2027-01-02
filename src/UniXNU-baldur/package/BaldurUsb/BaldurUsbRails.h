// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// The supplies of the USB PHYs and of the repeater chip behind them. They are on after fastboot or UEFI in every known case, but nothing
// else in macOS would keep or raise them, so each gets the vote Android gives it. What they feed at the same time (L1D, L3D: storage) is on
// anyway and is left alone. Votes go through one request slot of the application processor's RPMh interface that no other driver uses
// (Wi-Fi has slot 2, audio slot 1). The PMIC is read through the arbiter's observer channels, which cannot write.
// The repeater's reset line (eusb2_repeater@4f, reset-gpio: PMH0110 F, GPIO 14; high = the repeater runs) is the one PMIC pin this driver may
// write, and only when it is found low. The boot loader leaves the pin as a plain output (mode 1), whose input buffer is off: the real-time
// status (0x10) then says 0 whatever the pin does, so the level comes from the output register (0x44 bit 7) unless the input is on.
#include <kern/clock.h>
#include <pexpert/pexpert.h>
#include "BaldurUsbIo.h"
#include "PmicBus.h"
#include "QcomRpmh.h"
#include "RpmhTurn.h"

namespace {

struct Supply {
    const char *resource;       // qcom,resource-name
    uint16_t millivolts;        // within the device tree's limits: L4F 880..912, L15B 1800, L5B 3100..3148
    uint16_t peripheral;        // PMIC address << 8 | peripheral
    bool rests;                 // off while the port rests, as in Android
};
// For the PHYs, the repeater, the repeater. Its 1.8 V stay, so it keeps its settings; the other two took 15 mW in a sleep (measured at the cable, 1 January 2027).
constexpr Supply kSupplies[] = {{"L4F_E0", 880, 0x5c4, true}, {"L15B_E0", 1800, 0x1cf, false}, {"L5B_E0", 3104, 0x1c5, true}};
constexpr unsigned kSupplyCount = sizeof kSupplies / sizeof kSupplies[0];
constexpr uint32_t kRepeaterReset = 0x595;      // PMIC address << 8 | peripheral, as above

class PmicLook {
    Window core_ = {}, map_ = {}, observer_ = {}, owner_ = {}, own_ = {};
    uint32_t channels_ = 0;
    bool usable_ = false;

    struct Channel {
        const Window &channels;
        uint32_t block;
        uint32_t get(uint32_t at) const {return channels.get(block + at);}
        void put(uint32_t at, uint32_t value) const {channels.put(block + at, value);}
        static void microsecond() {usb_pause(1);}
    };

    int channel(uint32_t peripheral) const
    {
        for (uint32_t i = 0; i < channels_; ++i) {
            const uint32_t entry = map_.get(4 * i);
            if (entry && (entry & 0x1fff) == peripheral) return int(i);
        }
        return -1;
    }

    bool read(int channel, uint8_t reg, uint8_t *value) const
    {
        const baldur_pmic::Answer answer = baldur_pmic::exchange(Channel{observer_, 0x20 * uint32_t(channel)}, baldur_pmic::read(reg));
        if (answer.ok()) *value = uint8_t(answer.data);
        return answer.ok();
    }

    // Through the application processor's own channel, the only one that can write.
    bool own(int channel, bool read, uint8_t reg, uint8_t *value) const
    {
        const baldur_pmic::Answer answer = baldur_pmic::exchange(Channel{own_, 0x200 * uint32_t(channel)},
                                                                 read ? baldur_pmic::read(reg) : baldur_pmic::write(reg), *value);
        if (answer.ok() && read) *value = uint8_t(answer.data);
        return answer.ok();
    }

    struct Pin {
        uint8_t type, status, mode, out, enable;
        bool high() const {return (enable & 0x80) && (mode == 1 ? out & 0x80 : status & 1);}
    };
    bool readPin(int channel, Pin *pin) const
    {
        return read(channel, 0x04, &pin->type) && read(channel, 0x10, &pin->status) && read(channel, 0x40, &pin->mode) &&
               read(channel, 0x44, &pin->out) && read(channel, 0x46, &pin->enable);
    }

public:
    void open()
    {
        if (!core_.open(0x0c400000, 0x3000) || !map_.open(0x0c403000, 0x8000) || !observer_.open(0x0c4c0000, 0x40000)) return;
        const uint32_t version = core_.get(0);
        channels_ = core_.get(4) & 0x1fff;
        usable_ = version >= 0x80000000u && version < 0x90000000u && channels_ && 0x20 * channels_ <= 0x40000 && 4 * channels_ <= 0x8000;
        if (!usable_) usb_log("PMIC arbiter %08x with %u channels: not read", version, channels_);
    }

    void look(const char *when) const
    {
        for (const Supply &supply : kSupplies) {
            uint8_t type = 0, status = 0, low = 0, high = 0, enable = 0;
            const int at = usable_ ? channel(supply.peripheral) : -1;
            if (at < 0 || !read(at, 0x04, &type) || !read(at, 0x08, &status) || !read(at, 0x40, &low) || !read(at, 0x41, &high) ||
                !read(at, 0x46, &enable)) {
                usb_log("%s: supply %s cannot be read (channel %d)", when, supply.resource, at);
                continue;
            }
            usb_log("%s: supply %s %u mV %s (type %02x status %02x)", when, supply.resource, unsigned(high) << 8 | low, enable & 0x80 ? "on" : "OFF",
                    type, status);
        }
        Pin pin = {};
        const int at = usable_ ? channel(kRepeaterReset) : -1;
        if (at >= 0 && readPin(at, &pin)) {
            usb_log("%s: the repeater's reset line is %s (type %02x mode %02x out %02x enable %02x status %02x)", when,
                    pin.high() ? "high: it works" : "LOW: IT IS IN RESET", pin.type, pin.mode, pin.out, pin.enable, pin.status);
        } else {
            usb_log("%s: the repeater's reset line cannot be read (channel %d)", when, at);
        }
    }

    // After the supplies: takes the repeater out of reset if it is in reset, as Android does (eusb2_reset_ctrl_default: input and output on,
    // no pull, power source 1, medium strength). Nothing is written unless the block is ours and says twice that it is a PMIC pin.
    void releaseRepeater()
    {
        Pin pin = {};
        const int at = usable_ ? channel(kRepeaterReset) : -1;
        if (at < 0 || !readPin(at, &pin) || pin.high()) return;
        if (!owner_.open(0x0c42a000, 0x8000) || !own_.open(0x0c900000, 0x400000)) return;
        const uint32_t owner = owner_.get(4 * uint32_t(at)) & 7;
        uint8_t type = 0;
        if (owner || pin.type != 0x10 || !own(at, true, 0x04, &type) || type != 0x10) {
            usb_log("the repeater stays in reset: channel %d, owner %u, type %02x/%02x", at, owner, pin.type, type);
            return;
        }
        struct {uint8_t reg, value;} writes[] = {{0x42, 5}, {0x41, 1}, {0x45, 2}, {0x44, 0x80}, {0x40, 2}, {0x46, 0x80}};
        bool ok = true;
        for (auto &w : writes) ok = ok && own(at, false, w.reg, &w.value);
        usb_pause(20000);
        usb_log("the repeater is taken out of reset: %s", ok ? "written" : "THE PMIC REFUSED IT");
    }
};

class SupplyVotes {
    static constexpr unsigned kSlot = 0;
    static constexpr uint32_t kDatabaseBytes = 0x20000;

    Window rsc_ = {}, database_ = {};
    QcomRscLayout layout_ = {};
    static constexpr uint32_t kBlock = 0xd00;                   // qcom,tcs-offset
    uint32_t address_[kSupplyCount] = {};                       // of those that have answered
    bool away_ = false;

    uint32_t slot(uint32_t reg) const {return rsc_.get(kBlock + layout_.tcs_stride * kSlot + reg);}
    void apply(const QcomRpmhWrite *writes, unsigned count) const
    {
        for (unsigned i = 0; i < count; ++i) rsc_.put(kBlock + writes[i].offset, writes[i].value);
    }

    bool send(uint32_t address, uint32_t value) const
    {
        if (const uint32_t other = baldur_turn_take(BALDUR_TURN_USB, [] {usb_pause(1000);})) {
            usb_log("supply vote %08x=%x not sent: the request slot stays taken by %08x", address, value, other);
            return false;
        }
        const bool ok = sendAlone(address, value);
        baldur_turn_give(BALDUR_TURN_USB);
        return ok;
    }

    // One command; the slot's status and the command's own say when it is through. Its interrupt stays masked, others share the line.
    bool sendAlone(uint32_t address, uint32_t value) const
    {
        constexpr uint32_t issuedAndDone = 1u << 8 | 1u << 16;
        for (unsigned i = 0; !(slot(layout_.status) & 1u); ++i) {
            if (i == 200) {
                usb_log("supply vote %08x=%x not sent: the request slot is busy (%08x)", address, value, slot(layout_.status));
                return false;
            }
            IODelay(50);
        }
        if (rsc_.get(kBlock) & 1u << kSlot) rsc_.clear(kBlock, 1u << kSlot);
        QcomRpmhWrite writes[16];
        const unsigned count = qcom_rpmh_active_request(&layout_, kSlot, &address, &value, 1, writes, 16);
        if (!count) return false;
        apply(writes, count);
        for (unsigned i = 0; i < 1000; ++i) {
            IODelay(20);
            const uint32_t command = slot(layout_.cmd_msgid + 12);
            if ((slot(layout_.status) & 1u) && command != 0xffffffffu && (command & issuedAndDone) == issuedAndDone) {
                apply(writes, qcom_rpmh_finish(&layout_, kSlot, writes, 16));
                return true;
            }
        }
        usb_log("supply vote %08x=%x got no answer (%08x)", address, value, slot(layout_.status));
        return false;
    }

public:
    // Number of supplies that acknowledged voltage, mode and enable.
    unsigned vote()
    {
        if (!rsc_.open(0x18920000, 0x10000) || !database_.open(0x81c60000, kDatabaseBytes)) return 0;     // rsc@18900000 drv-2, cmd-db@81c60000
        if (database_.get(4) != QCOM_CMD_DB_MAGIC) {
            usb_log("no resource database (%08x)", database_.get(4));
            return 0;
        }
        uint8_t *copy = static_cast<uint8_t *>(IOMallocData(kDatabaseBytes));
        if (!copy) return 0;
        for (uint32_t at = 0; at < kDatabaseBytes; at += 4) {
            const uint32_t word = database_.get(at);
            memcpy(copy + at, &word, 4);
        }
        layout_ = qcom_rsc_layout(rsc_.get(0));
        unsigned good = 0;
        for (unsigned i = 0; i < kSupplyCount; ++i) {
            const Supply &supply = kSupplies[i];
            QcomRpmhResource resource = {};
            const bool known = qcom_cmd_db_find(copy, kDatabaseBytes, supply.resource, &resource) == QcomRpmhOk;
            // The voltage before the switch, so that a supply that was off comes up right. Mode 7: high power, as the device tree starts them.
            const bool ok = known && send(resource.address + 8, 7) && send(resource.address, supply.millivolts) && send(resource.address + 4, 1);
            usb_log("supply %s (%08x): %u mV, on: %s", supply.resource, resource.address, supply.millivolts,
                    ok ? "acknowledged" : known ? "NO ANSWER" : "unknown to the database");
            address_[i] = ok ? resource.address : 0;
            good += ok;
        }
        IOFreeData(copy, kDatabaseBytes);
        usb_pause(2000);
        return good;
    }

    // The port rests, its controller and PHYs are off: what only feeds them goes too. back() before anything of them is touched again.
    void leave()
    {
        if (!away_) away_ = true, each(0, "off");
    }
    void back()
    {
        if (!away_) return;
        away_ = false;
        each(1, "on");
        usb_pause(2000);
    }

private:
    void each(uint32_t enable, const char *state) const
    {
        for (unsigned i = 0; i < kSupplyCount; ++i)
            if (kSupplies[i].rests && address_[i] && !send(address_[i] + 4, enable)) usb_log("supply %s does NOT go %s", kSupplies[i].resource, state);
    }
};

}  // namespace

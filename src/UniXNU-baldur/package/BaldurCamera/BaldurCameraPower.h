// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// The cameras' supplies, clock and PMIC pins. Supplies are asked for through one request slot of the application processor's RPMh interface
// (slot 0, which only the USB driver uses, once at its start) and looked at through the PMIC arbiter, so a supply counts as on only when the
// PMIC itself says so, at the right voltage. A supply that was on before is used as it is and never switched off here.
// The way to the PMIC and to RPMh is package/BaldurUsb/BaldurUsbRails.h's; the order of the steps is UniXNU-iceland's (package/camera).
#include "BaldurCameraBoard.h"
#include "BaldurCameraIo.h"
#include "PmicBus.h"
#include "QcomRpmh.h"

// Request slot 0 and the multimedia bus have more than one user in this kernel, and for RPMh all of them are one: a request can be mixed with
// another's, and the last word about a bus counts, so one's "off" would take the bus from under the other and the machine would stop (FaceTime:
// camera and video coder at once). BaldurVideo, BaldurSd and the cameras therefore take turns at the slot by one word, and BaldurVideo and the
// cameras keep book of what each needs in the others (Sm8750MmVotes.h, from the OnePlus Pad 2 Pro's port).
#include "Sm8750MmVotes.h"
extern "C" {extern volatile uint32_t sm8750_rpmh_drv2_owner, sm8750_mm_votes_owner, sm8750_mm_votes[SM8750_MM_WORDS];}

namespace {

class Pmic {
    Window core_ = {}, map_ = {}, observer_ = {}, owner_ = {}, own_ = {};
    uint32_t channels_ = 0;

    int channel(uint32_t peripheral) const
    {
        for (uint32_t i = 0; i < channels_; ++i) {
            const uint32_t entry = map_.get(4 * i);
            if (entry && (entry & 0x1fff) == peripheral) return int(i);
        }
        return -1;
    }

    struct Channel {
        const Window &channels;
        uint32_t block;
        uint32_t get(uint32_t at) const {return channels.get(block + at);}
        void put(uint32_t at, uint32_t value) const {channels.put(block + at, value);}
        static void microsecond() {camera_pause(1);}
    };

public:
    bool open()
    {
        if (channels_) return true;
        if (!core_.open(0x0c400000, 0x3000) || !map_.open(0x0c403000, 0x8000) || !observer_.open(0x0c4c0000, 0x40000) ||
            !owner_.open(0x0c42a000, 0x8000) || !own_.open(0x0c900000, 0x400000)) return false;
        const uint32_t version = core_.get(0), count = core_.get(4) & 0x1fff;
        if (version < 0x80000000u || version >= 0x90000000u || !count || 4 * count > 0x8000 || 0x20 * count > 0x40000 || 0x200 * count > 0x400000) {
            camera_log("PMIC arbiter %08x with %u channels: not the expected one", version, count);
            return false;
        }
        channels_ = count;
        return true;
    }

    // Through an observer channel, which cannot write. One read in some dozens used to bring another register's value (log 29: a supply of "type 10") or was
    // dropped, and now and then a camera did not come on, "its pins are not free": other drivers were on the bus at the same moment, which PmicBus.h rules out.
    // A wrong word about a voltage must not switch anything, so until a run has shown that it is really over, a value still has to come twice, and the log
    // says when it does not.
    bool read(uint32_t peripheral, uint8_t reg, uint8_t *value) const
    {
        const int at = channel(peripheral);
        if (at < 0) return false;
        const Channel channel{observer_, 0x20 * uint32_t(at)};
        int before = -1;
        uint32_t status = 0, refusal = 0;
        for (unsigned i = 0; i < 12; ++i) {
            const baldur_pmic::Answer answer = baldur_pmic::exchange(channel, baldur_pmic::read(reg));
            status = answer.status;
            if (!answer.ok()) {
                refusal = status;
                if (!(status & baldur_pmic::Done)) break;
                before = -1;
                camera_pause(100);
                continue;
            }
            *value = uint8_t(answer.data);
            if (before >= 0 && before != *value) camera_log("PMIC %03x.%02x: %02x, then %02x", peripheral, reg, before, *value);
            if (before == *value) {
                if (refusal) camera_log("PMIC %03x.%02x: refused once (%08x), then read", peripheral, reg, refusal);
                return true;
            }
            before = *value;
        }
        camera_log("PMIC %03x.%02x cannot be read (%08x)", peripheral, reg, refusal ? refusal : status);
        return false;
    }

    // Only to a peripheral the PMIC gave to the application processor, and read back. The registers written here hold a state (mode, level,
    // strength, on), so the same value once more does no harm when a command was dropped.
    bool write(uint32_t peripheral, uint8_t reg, uint8_t value) const
    {
        const int at = channel(peripheral);
        if (at < 0 || (owner_.get(4 * uint32_t(at)) & 7)) return false;
        for (unsigned i = 0; i < 3; ++i) {
            if (i) camera_pause(100);
            uint8_t back = 0;
            const baldur_pmic::Answer answer = baldur_pmic::exchange(Channel{own_, 0x200 * uint32_t(at)}, baldur_pmic::write(reg), value);
            if (answer.ok()) {
                if (read(peripheral, reg, &back) && back == value) return true;
            } else if (!(answer.status & baldur_pmic::Done)) {
                break;
            }
        }
        return false;
    }
};

// A PMIC pin that is an output while a camera is on, and afterwards what it was before.
struct Pad {
    uint16_t peripheral;
    bool taken;
    uint8_t mode, source, drive, enable;                            // as found

    enum : uint8_t {Type = 0x04, Subtype = 0x05, Mode = 0x40, Supply = 0x41, Pull = 0x42, Source = 0x44, Drive = 0x45, Enable = 0x46};

    bool look(const Pmic &pmic, const char *what, const char *when) const
    {
        uint8_t v[8] = {};
        static const uint8_t regs[8] = {Type, Subtype, Mode, Supply, Pull, Source, Drive, Enable};
        for (unsigned i = 0; i < 8; ++i)
            if (!pmic.read(peripheral, regs[i], &v[i])) {
                camera_log("%s: pin %03x (%s) cannot be read", when, peripheral, what);
                return false;
            }
        camera_log("%s: pin %03x (%s) type %02x.%02x mode %02x supply %02x pull %02x out %02x drive %02x enable %02x", when, peripheral, what, v[0],
                   v[1], v[2], v[3], v[4], v[5], v[6], v[7]);
        return true;
    }

    // A digital low voltage pin on supply 0, not analog, a push-pull output: what the device tree says. Anything else is not touched.
    bool take(const Pmic &pmic)
    {
        if (taken) return true;
        uint8_t type = 0, subtype = 0, supply = 0;
        if (!pmic.read(peripheral, Type, &type) || !pmic.read(peripheral, Subtype, &subtype) || !pmic.read(peripheral, Supply, &supply) ||
            !pmic.read(peripheral, Mode, &mode) || !pmic.read(peripheral, Source, &source) || !pmic.read(peripheral, Drive, &drive) ||
            !pmic.read(peripheral, Enable, &enable)) return false;
        if (type != 0x10 || subtype < 0x10 || subtype > 0x15 || (supply & 7) || (mode & 3) == 3 || (drive & 0x30)) {
            camera_log("pin %03x is not as expected (type %02x.%02x mode %02x supply %02x drive %02x): left alone", peripheral, type, subtype, mode,
                       supply, drive);
            return false;
        }
        taken = true;
        return true;
    }

    // source: 0x00 low, 0x80 high, 3 the clock (function 2).
    bool output(const Pmic &pmic, uint8_t wanted) const
    {
        bool ok = taken;
        uint8_t now = 0;
        ok = ok && pmic.read(peripheral, Drive, &now) && ((now & 3) == 2 || pmic.write(peripheral, Drive, uint8_t((now & ~3u) | 2)));   // medium
        ok = ok && pmic.write(peripheral, Source, wanted);
        ok = ok && pmic.read(peripheral, Mode, &now) && ((now & 3) == 1 || pmic.write(peripheral, Mode, 1));                          // output
        ok = ok && pmic.read(peripheral, Enable, &now) && ((now & 0x80) || pmic.write(peripheral, Enable, uint8_t(now | 0x80)));
        if (!ok) camera_log("pin %03x does not take %02x", peripheral, wanted);
        return ok;
    }

    bool back(const Pmic &pmic)
    {
        if (!taken) return true;
        const bool ok = pmic.write(peripheral, Source, source) && pmic.write(peripheral, Mode, mode) && pmic.write(peripheral, Enable, enable) &&
                        pmic.write(peripheral, Drive, drive);
        if (!ok) camera_log("pin %03x is not back as it was", peripheral);
        taken = !ok;
        return ok;
    }
};

class Votes {
    static constexpr unsigned kSlot = 0;
    static constexpr uint32_t kDisplayLevel = 384;
    static constexpr uint32_t kDatabaseBytes = 0x20000, kBlock = 0xd00;     // cmd-db@81c60000; qcom,tcs-offset
    Window rsc_ = {}, database_ = {};
    QcomRscLayout layout_ = {};
    uint8_t *copy_ = nullptr;                                               // of the resource database, kept
    bool usable_ = false;

    uint32_t slot(uint32_t reg) const {return rsc_.get(kBlock + layout_.tcs_stride * kSlot + reg);}
    void apply(const QcomRpmhWrite *writes, unsigned count) const
    {
        for (unsigned i = 0; i < count; ++i) rsc_.put(kBlock + writes[i].offset, writes[i].value);
    }
    bool find(const char *name, QcomRpmhResource *resource) const
    {
        if (usable_ && qcom_cmd_db_find(copy_, kDatabaseBytes, name, resource) == QcomRpmhOk) return true;
        camera_log("%s is not in the resource database", name);
        return false;
    }

    // Who may use a request slot now. Released only by its holder.
    static bool lock()
    {
        for (unsigned ms = 0;; ++ms) {
            uint32_t nobody = 0;
            if (__atomic_compare_exchange_n(&sm8750_rpmh_drv2_owner, &nobody, uint32_t(Sm8750MmTagCamera), false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return true;
            if (ms == 2000) {
                camera_log("the way to RPMh stays taken by %#x: nothing voted", nobody);
                return false;
            }
            camera_pause(1000);
        }
    }
    static void unlock() {__atomic_store_n(&sm8750_rpmh_drv2_owner, 0u, __ATOMIC_RELEASE);}

    static constexpr const char *kShared[SM8750_MM_RESOURCES] = {"mxc.lvl", "mmcx.lvl", "MM1"};
    static uint32_t sharedAddress(void *self, unsigned i)
    {
        QcomRpmhResource r = {};
        return static_cast<const Votes *>(self)->find(kShared[i], &r) ? r.address : 0;
    }
    static int sharedLevel(void *self, unsigned i, uint32_t level, uint32_t *index)
    {
        QcomRpmhResource r = {};
        return static_cast<const Votes *>(self)->find(kShared[i], &r) && qcom_rpmh_level_index(&r, level, index) == QcomRpmhOk ? 0 : -1;
    }
    static int sharedSend(void *self, const Sm8750MmCmd *commands, unsigned count)
    {
        for (unsigned i = 0; i < count; ++i) if (!static_cast<const Votes *>(self)->send("shared", commands[i].addr, commands[i].data)) return -1;
        return 0;
    }
    static void sharedSleep(void *, uint32_t ms) {camera_pause(1000 * ms);}

    bool send(const char *name, uint32_t address, uint32_t value) const
    {
        if (!lock()) return false;
        const bool ok = sendAlone(name, address, value);
        unlock();
        return ok;
    }

    // One command; the slot's status and the command's own say when it is through. Its interrupt stays masked, others share the line.
    bool sendAlone(const char *name, uint32_t address, uint32_t value) const
    {
        constexpr uint32_t issuedAndDone = 1u << 8 | 1u << 16;
        for (unsigned i = 0; !(slot(layout_.status) & 1u); ++i) {
            if (i == 200) {
                camera_log("%s: vote %08x=%x not sent, the request slot is busy (%08x)", name, address, value, slot(layout_.status));
                return false;
            }
            camera_pause(50);
        }
        if (rsc_.get(kBlock) & 1u << kSlot) rsc_.clear(kBlock, 1u << kSlot);
        QcomRpmhWrite writes[16];
        const unsigned count = qcom_rpmh_active_request(&layout_, kSlot, &address, &value, 1, writes, 16);
        if (!count) return false;
        apply(writes, count);
        for (unsigned i = 0; i < 1000; ++i) {
            camera_pause(20);
            const uint32_t command = slot(layout_.cmd_msgid + 12);
            if ((slot(layout_.status) & 1u) && command != 0xffffffffu && (command & issuedAndDone) == issuedAndDone) {
                apply(writes, qcom_rpmh_finish(&layout_, kSlot, writes, 16));
                return true;
            }
        }
        camera_log("%s: vote %08x=%x got no answer (%08x)", name, address, value, slot(layout_.status));
        return false;
    }

public:
    bool open()
    {
        if (usable_) return true;
        if (!rsc_.open(0x18920000, 0x10000) || !database_.open(0x81c60000, kDatabaseBytes)) return false;    // rsc@18900000, drv-2
        if (database_.get(4) != QCOM_CMD_DB_MAGIC) {
            camera_log("no resource database (%08x)", database_.get(4));
            return false;
        }
        if (!copy_) copy_ = static_cast<uint8_t *>(camera_buffer(kDatabaseBytes));
        if (!copy_) return false;
        for (uint32_t at = 0; at < kDatabaseBytes; at += 4) {
            const uint32_t word = database_.get(at);
            memcpy(copy_ + at, &word, 4);
        }
        layout_ = qcom_rsc_layout(rsc_.get(0));
        usable_ = true;
        return true;
    }

    // The voltage before the switch, as Linux and Android do. Mode 7: high power, the device tree's initial mode.
    bool strong(const Supply &s) const
    {
        QcomRpmhResource r = {};
        return find(s.resource, &r) && send(s.resource, r.address + 8, 7);
    }
    bool voltage(const Supply &s) const
    {
        QcomRpmhResource r = {};
        return strong(s) && find(s.resource, &r) && send(s.resource, r.address, s.millivolts);
    }
    bool rail(const Supply &s, bool on) const
    {
        QcomRpmhResource r = {};
        return find(s.resource, &r) && send(s.resource, r.address + 4, on);
    }
    bool clock(const char *name, bool on) const
    {
        QcomRpmhResource r = {};
        return find(name, &r) && send(name, r.address + 4, on);
    }
    bool level(const char *name, uint32_t level) const
    {
        QcomRpmhResource r = {};
        uint32_t index = 0;
        return find(name, &r) && qcom_rpmh_level_index(&r, level, &index) == QcomRpmhOk && send(name, r.address, index);
    }
    // The multimedia bus and the two levels under it. The levels are the display's (384), so asking for them only repeats what it asked for;
    // they are given back never, because the display needs them.
    bool multimedia(bool on)
    {
        const Sm8750MmVotesOps ops = {this, sharedAddress, sharedLevel, sharedSend, sharedSleep, nullptr};
        Sm8750MmVotes shared = {};
        shared.words = sm8750_mm_votes;
        shared.lock = &sm8750_mm_votes_owner;
        shared.tag = Sm8750MmTagCamera;
        shared.client = SM8750_MM_CAMERA;
        shared.floor[SM8750_MM_MXC] = shared.floor[SM8750_MM_MMCX] = kDisplayLevel;
        shared.ops = &ops;
        const uint32_t need[SM8750_MM_RESOURCES] = {on ? kDisplayLevel : 0, on ? kDisplayLevel : 0, on ? SM8750_MM_BCM_ON : 0};
        const int error = sm8750_mm_votes_update(&shared, SM8750_MM_ALL, need);
        if (error || gCareful) camera_log("multimedia bus %s: %d, votes sent for %x, now %u %u %08x", on ? "wanted" : "given back", error, shared.sentMask, shared.vote[0], shared.vote[1],
                   shared.vote[2]);
        return !error;
    }
    // A bus node: commit, valid, average, peak.
    bool bus(const char *name, uint32_t average, uint32_t peak) const
    {
        QcomRpmhResource r = {};
        return find(name, &r) && send(name, r.address, 1u << 30 | 1u << 29 | average << 14 | peak);
    }
};

class Rails {
    const Supply *voted_[8] = {};

    struct State {
        uint8_t type, status, low, high, mode, enable;
        uint16_t mv() const {return uint16_t(high << 8 | low);}
        bool on() const {return enable & 0x80;}
        bool strong() const {return (mode & 7) == 7;}
    };
    bool read(const Supply &s, State *v) const
    {
        return pmic.read(s.peripheral, 0x04, &v->type) && pmic.read(s.peripheral, 0x08, &v->status) && pmic.read(s.peripheral, 0x40, &v->low) &&
               pmic.read(s.peripheral, 0x41, &v->high) && pmic.read(s.peripheral, 0x45, &v->mode) &&
               pmic.read(s.peripheral, 0x46, &v->enable) && v->type == 0x04;     // an LDO
    }
    static bool right(const Supply &s, const State &v) {return v.mv() >= s.least && v.mv() <= s.most;}

public:
    Pmic pmic;
    Votes votes;

    bool open() {return pmic.open() && votes.open();}

    bool look(const Supply &s, const char *when) const
    {
        State v = {};
        if (!read(s, &v)) {
            camera_log("%s: supply %s cannot be read (type %02x)", when, s.resource, v.type);
            return false;
        }
        camera_log("%s: supply %s %u mV %s (status %02x, mode %02x)", when, s.resource, v.mv(), v.on() ? "on" : "off", v.status, v.mode);
        return true;
    }

    // A supply of the PHY that others keep on, where this driver asks for no voltage and no switch, only for enough current: a PHY takes up to
    // 151 mA (dt 27213), an LDO in its saving mode gives 30 (dt 8386). More than enough does nobody any harm, so it stays that way.
    bool forPhy(const Supply &s) const
    {
        State v = {};
        if (!read(s, &v) || !v.on() || !right(s, v)) {
            (void)look(s, "PHY");
            camera_log("supply %s is not on at the PHY's voltage", s.resource);
            return false;
        }
        if (v.strong()) return true;
        const uint8_t before = v.mode;
        const bool asked = votes.strong(s);
        camera_pause(200);
        (void)read(s, &v);
        camera_log("supply %s: full current asked for, mode %02x -> %02x, %u mV %s", s.resource, before, v.mode, v.mv(), v.on() ? "on" : "OFF");
        return asked && v.on() && right(s, v);
    }

    bool on(const Supply &s)
    {
        State v = {};
        if (!read(s, &v)) {
            camera_log("supply %s cannot be read: not asked for", s.resource);
            return false;
        }
        if (v.on()) {
            const bool mine = held(s);
            if (!right(s, v) || (!mine && gCareful)) camera_log("supply %s was on, %u mV: %s", s.resource, v.mv(), right(s, v) ? "used as it is" : "NOT THE CAMERA'S VOLTAGE");
            return right(s, v);
        }
        unsigned free = 0;
        while (free < 8 && voted_[free]) ++free;
        if (free == 8) return false;
        const uint16_t before = v.mv();
        voted_[free] = &s;
        bool ok = votes.voltage(s);
        for (unsigned i = 0; ok && i < 20; ++i) {                   // the set point follows before the switch, or else must at least not be too high
            ok = read(s, &v);
            if (ok && right(s, v)) break;
            camera_pause(100);
        }
        if (ok && v.mv() > s.most) {
            camera_log("supply %s stays set to %u mV, %u asked for: NOT switched on", s.resource, v.mv(), s.millivolts);
            ok = false;
        }
        ok = ok && votes.rail(s, true);
        for (unsigned i = 0; ok && i < 20; ++i) {                   // 2 ms; what is on at a wrong voltage goes off at the first look
            camera_pause(100);
            if (!read(s, &v)) ok = false;
            else if (v.on() && (!right(s, v) || (v.status & 0x80))) break;
        }
        ok = ok && v.on() && right(s, v) && (v.status & 0x80);
        if (!ok || gCareful) camera_log("supply %s: asked for %u mV (was set to %u): %u mV %s, status %02x: %s", s.resource, s.millivolts, before, v.mv(),
                   v.on() ? "on" : "off", v.status, ok ? "good" : "NOT GOOD");
        if (!ok) off(s, true);
        return ok;
    }

    bool held(const Supply &s) const
    {
        for (const Supply *voted : voted_) if (voted == &s) return true;
        return false;
    }

    // Only what this driver switched on; a shared one stays on, because another driver may count on it by now.
    void off(const Supply &s, bool always = false)
    {
        for (const Supply *&voted : voted_) {
            if (voted != &s) continue;
            if (s.shared && !always) return;
            State v = {};
            const bool sent = votes.rail(s, false);
            camera_pause(1000);
            const bool known = read(s, &v);
            if (!sent || !known || v.on()) camera_log("supply %s off: %s, it reads %s", s.resource, sent ? "asked" : "NOT ASKED", known ? v.on() ? "ON" : "off" : "nothing");
            if (sent) voted = nullptr;
            return;
        }
    }
};

}  // namespace

// SPDX-License-Identifier: BSD-2-Clause-Patent
// How the torch goes on and off, and what ends it. No kernel call, so that the host tests run exactly this; TorchSpmi.h brings the registers.
//
//   on       look (nothing is written if an output is on already or a fault stands), keep what every register holds, then the settings of a
//            torch, each read back, then the block, and the outputs last
//   lit      every register that decides about the current must still say what was written, and no fault may stand
//   off      the outputs first, then the block; the settings go back only when the outputs are off for certain: "Step" back at the flash's
//            12.5 mA under an output that is still on would make it two and a half times as bright
//
// Only the registers and bits in kFields are ever written, and never a value of a flash: 5 mA steps, no timer, no pin of the camera.
#pragma once
#include "TorchHw.h"

namespace baldur_torch {

enum class Why : uint8_t {
    None, Asked, TimeUp, Dark, Sleep, Leaving, Hot, LowSupply, Short, NoAnswer, Changed, Taken, NotTaken, Owed
};
constexpr const char *kWhy[] = {
    "nothing", "asked for", "its time is over", "the panel is dark", "macOS goes to sleep", "restart or power off", "THE BLOCK IS TOO HOT",
    "THE SUPPLY IS TOO LOW", "SHORT CIRCUIT AT THE LED", "THE PMIC DOES NOT ANSWER",
    "SOMEBODY ELSE CHANGED THE SETTINGS", "an output is on that is not ours", "THE PMIC DID NOT TAKE A SETTING", "THE LAST SWITCHING OFF IS NOT DONE"
};
constexpr const char *text(Why why) {return kWhy[unsigned(why)];}

struct Status {
    uint8_t one = 0, two = 0, three = 0, live = 0;

    uint8_t each(unsigned bit) const            // one bit for each output, from Status1
    {
        uint8_t outputs = 0;
        for (unsigned n = 0; n < kOutputs; ++n) outputs |= uint8_t((one >> (2 * n + bit) & 1) << n);
        return outputs;
    }
    uint8_t shorted() const {return each(0);}
    uint8_t open() const {return each(1);}      // told, but no reason to stop: an output without an LED always says so
    bool same(const Status &s) const {return one == s.one && two == s.two && three == s.three && live == s.live;}
    Why judge(uint8_t outputs) const
    {
        if (shorted() & outputs) return Why::Short;
        if (two & kHot) return Why::Hot;
        if (two & kLowSupply) return Why::LowSupply;
        return Why::None;
    }
};

struct Field {uint8_t reg, mask;};
constexpr Field kFields[] = {                   // in the order in which they go back
    {Outputs, kAll}, {Module, 0x80},
    {Timer + 0, 0xff}, {Timer + 1, 0xff}, {Timer + 2, 0xff}, {Timer + 3, 0xff},
    {Strobe + 0, 0x7f}, {Strobe + 1, 0x7f}, {Strobe + 2, 0x7f}, {Strobe + 3, 0x7f},
    {Target + 0, 0x7f}, {Target + 1, 0x7f}, {Target + 2, 0x7f}, {Target + 3, 0x7f},
    {Clamp, 0x7f}, {Step, kAll},
};
constexpr unsigned kFieldCount = sizeof kFields / sizeof kFields[0];
static_assert(kFields[0].reg == Outputs && kFields[1].reg == Module && kFields[kFieldCount - 1].reg == Step);

template <typename Bus>
class Torch {
    Bus &bus_;
    uint8_t found_[kFieldCount] = {};
    uint8_t outputs_ = 0, steps_ = 0;           // what is on, and how bright
    uint32_t touched_ = 0;                      // a bit for each of kFields: written since found_ was taken, and not back yet

    static int index(uint8_t reg)
    {
        for (unsigned i = 0; i < kFieldCount; ++i)
            if (kFields[i].reg == reg) return int(i);
        return -1;
    }
    // The reading back decides, not what the arbiter says of the write.
    bool store(uint8_t reg, uint8_t mask, uint8_t value)
    {
        uint8_t back = 0;
        for (unsigned tries = 0; tries < 3; ++tries) {
            (void)bus_.write(reg, value);
            if (bus_.read(reg, &back) && !((back ^ value) & mask)) return true;
            bus_.pause(20);
        }
        failed = reg;
        got = back;
        return false;
    }
    bool put(uint8_t reg, uint8_t mask, uint8_t value)
    {
        const int i = index(reg);
        uint8_t before = 0;
        if (i < 0 || (mask & ~kFields[i].mask) || (value & ~mask)) return false;
        if (!bus_.read(reg, &before)) {
            failed = reg;
            return false;
        }
        if ((before & mask) == value) return true;
        touched_ |= 1u << i;                    // before the write: it may arrive even if its answer does not
        return store(reg, mask, uint8_t((before & ~mask) | value));
    }
    bool each(uint8_t outputs, uint8_t reg, uint8_t mask, uint8_t value)
    {
        for (unsigned n = 0; n < kOutputs; ++n)
            if ((outputs & 1u << n) && !put(uint8_t(reg + n), mask, value)) return false;
        return true;
    }

public:
    Status status;                              // as last read
    uint8_t failed = 0, got = 0;                // the register that did not do as told

    constexpr explicit Torch(Bus &bus) : bus_(bus) {}
    bool lit() const {return outputs_ != 0;}
    bool owed() const {return touched_ && !outputs_;}

    bool readStatus() {return bus_.read(Status1, &status.one) && bus_.read(Status2, &status.two) && bus_.read(Status3, &status.three) && bus_.read(Live, &status.live);}

    // Nothing is left on when this returns anything but None.
    Why light(uint8_t outputs, uint8_t steps)
    {
        if (outputs_ || touched_) return Why::Owed;
        if (!outputs || (outputs & ~kAll) || !steps || steps > kSteps[kHighest]) return Why::NotTaken;
        for (unsigned i = 0; i < kFieldCount; ++i)
            if (!bus_.read(kFields[i].reg, &found_[i])) {
                failed = kFields[i].reg;
                return Why::NoAnswer;
            }
        if (found_[0] & kAll) return Why::Taken;
        if (!readStatus()) return Why::NoAnswer;
        Why why = status.judge(outputs);
        if (why != Why::None) return why;
        const bool set = put(Step, outputs, outputs) && put(Clamp, 0x7f, kSteps[kHighest] - 1) && each(outputs, Target, 0x7f, uint8_t(steps - 1)) &&
                         each(outputs, Strobe, 0x7f, kBySoftware) && each(outputs, Timer, 0xff, 0) && put(Module, 0x80, 0x80);
        if (set) {
            outputs_ = outputs;
            steps_ = steps;
            if (put(Outputs, outputs, outputs)) {
                bus_.pause(5000);
                why = look();
                if (why == Why::None) return why;
            } else why = Why::NotTaken;
        } else why = Why::NotTaken;
        const uint8_t reg = failed, value = got;
        (void)dark();
        failed = reg, got = value;
        return why;
    }

    // Another brightness while it is lit. On an error it is still lit, and the caller switches it off.
    Why change(uint8_t steps)
    {
        if (!outputs_ || !steps || steps > kSteps[kHighest]) return Why::NotTaken;
        steps_ = steps;
        return each(outputs_, Target, 0x7f, uint8_t(steps - 1)) ? look() : Why::NotTaken;
    }

    // Is all well? A fault counts more than a setting that it may have changed.
    Why look()
    {
        uint8_t on = 0, module = 0, step = 0, clamp = 0, target = 0;
        if (!readStatus()) return Why::NoAnswer;
        const Why why = status.judge(outputs_);
        if (why != Why::None) return why;
        if (!bus_.read(Outputs, &on) || !bus_.read(Module, &module) || !bus_.read(Step, &step) || !bus_.read(Clamp, &clamp)) return Why::NoAnswer;
        failed = (on & kAll) != outputs_ ? Outputs : !(module & 0x80) ? Module : (step & outputs_) != outputs_ ? Step : (clamp & 0x7f) != kSteps[kHighest] - 1 ? Clamp : 0;
        got = failed == Outputs ? on : failed == Module ? module : failed == Step ? step : clamp;
        for (unsigned n = 0; n < kOutputs && !failed; ++n) {
            if (!(outputs_ & 1u << n)) continue;
            if (!bus_.read(uint8_t(Target + n), &target)) return Why::NoAnswer;
            if ((target & 0x7f) != steps_ - 1) failed = uint8_t(Target + n), got = target;
        }
        return failed ? Why::Changed : Why::None;
    }

    // Everything back as it was found. Goes on after an error: each write may be the one that arrives. False: call it again later.
    bool dark()
    {
        outputs_ = 0;
        if (!touched_) return true;
        const auto back = [this](unsigned i, uint8_t value) {
            touched_ |= 1u << i;
            return store(kFields[i].reg, kFields[i].mask, value);
        };
        if (!back(0, found_[0])) {
            const uint8_t reg = failed, value = got;
            (void)back(1, uint8_t(found_[1] & ~0x80));
            for (unsigned n = 0; n < kOutputs; ++n)                 // if nothing helps, then at least as little light as there is
                if (touched_ & 1u << index(uint8_t(Target + n))) (void)bus_.write(uint8_t(Target + n), 0);
            failed = reg, got = value;
            return false;
        }
        touched_ &= ~1u;
        for (unsigned i = 1; i < kFieldCount; ++i)
            if ((touched_ & 1u << i) && back(i, found_[i])) touched_ &= ~(1u << i);
        return !touched_;
    }

    // An output that was on before this driver did anything: left over from a kernel that stopped without a word.
    bool leftover(uint8_t *on)
    {
        *on = 0;
        if (outputs_ || touched_ || !bus_.read(Outputs, on)) return false;
        *on &= kAll;
        if (!*on) return true;
        const bool out = put(Outputs, kAll, 0);
        const bool off = put(Module, 0x80, 0);
        touched_ = 0;                           // what was found is not to come back
        return out && off;
    }
};

}  // namespace baldur_torch

// SPDX-License-Identifier: BSD-2-Clause-Patent
// The way to one block of a PMIC, for the torch the flash LED block: the PMIC arbiter (version 8), its bus 0. package/BaldurRing uses this file for
// a PMIC pin. Reads go through the block's observer channel, which cannot write;
// writes through the block's own channel, which is mapped only when the arbiter's table gives the block to us (execution environment 0). Both
// channels belong to this one block, so no lock with the other users of the arbiter is needed. Windows and commands are those that
// package/BaldurClock (reads), package/BaldurCamera and package/BaldurWifi (writes) use on this tablet.
#pragma once
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IOLib.h>
#include "TorchHw.h"

#ifndef BT_LOG                                  // a driver that borrows this file names itself
#define BT_LOG(format, ...) IOLog("BALDUR Torch: " format "\n", ##__VA_ARGS__)
#endif

namespace baldur_torch {

#ifdef BALDUR_TORCH_MODEL                       // tests/torch_host.cpp stands in for the registers
uint32_t model_get(uint64_t at);
void model_put(uint64_t at, uint32_t value);
#endif

struct Window {
    IOMemoryMap *map = nullptr;
    volatile uint32_t *va = nullptr;
    uint64_t pa = 0;

    bool open(uint64_t base, uint64_t size)
    {
        IODeviceMemory *memory = IODeviceMemory::withRange(base, size);
        map = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
        if (memory) memory->release();
        va = map ? reinterpret_cast<volatile uint32_t *>(map->getVirtualAddress()) : nullptr;
        pa = base;
        return va != nullptr;
    }
    void close()
    {
        va = nullptr;
        if (map) map->release();
        map = nullptr;
    }
#ifdef BALDUR_TORCH_MODEL
    uint32_t get(uint32_t at) const {return model_get(pa + at);}
    void put(uint32_t at, uint32_t value) const {model_put(pa + at, value);}
#else
    uint32_t get(uint32_t at) const {return va[at / 4];}
    void put(uint32_t at, uint32_t value) const
    {
        va[at / 4] = value;
        __asm__ volatile("dsb sy" ::: "memory");
    }
#endif
};

struct Block {
    uint32_t peripheral;                        // PMIC address << 8 | peripheral
    uint8_t type;
    int subtype;                                // -1: any
    const char *name;
};
constexpr Block kFlashLed = {kPeripheral, kType, kSubtype, "the flash LED block"};

class Bus {
    // live.dts arbiter@c400000 "core", "chnl_map", "chnls", "obsrvr" (qcom,ee = 0) and its bus 0, spmi@c426000 "chnl_owner". The other bus,
    // spmi@c437000, has channels and a table of its own behind those of bus 0; the PMH0101 is not on it.
    static constexpr uint64_t kCore = 0x0c400000, kMap = 0x0c403000, kOwners = 0x0c42a000, kOwn = 0x0c900000, kObservers = 0x0c4c0000;
    static constexpr uint32_t kCommand = 0x00, kStatus = 0x08, kWriteData = 0x10, kReadData = 0x18, kReadLong = 1u << 27;
    static constexpr uint32_t kDone = 1u << 0, kErrors = 0x3e;          // failed, denied, dropped; version 8.5 uses two bits more

    Window observer_, own_;
    const Block block_;

    // One byte, or a negative error.
    static int transfer(const Window &channel, uint32_t command)
    {
        channel.put(kCommand, command);
        for (unsigned us = 0; us < 2000; ++us) {
            IODelay(1);
            const uint32_t status = channel.get(kStatus);
            if (!(status & kDone)) continue;
            return status & kErrors ? -5 : int(channel.get(kReadData) & 0xff);
        }
        return -110;
    }

    // Until it says the same twice: on this tablet one read in some dozens brings the register asked for before (package/BaldurCamera).
    static int steady(const Window &channel, uint8_t reg)
    {
        int before = -1;
        for (unsigned i = 0; i < 6; ++i) {
            const int now = transfer(channel, kReadLong | uint32_t(reg) << 4);
            if (now < 0 || now == before) return now;
            before = now;
        }
        return -11;
    }

public:
    constexpr explicit Bus(const Block &block = kFlashLed) : block_(block) {}

    uint32_t errors = 0;
    int last = 0;                               // the last error

    // Finds the block's channel and says whose it is. True: it can be read. True in *ours: the arbiter lets us write.
    bool find(bool *ours)
    {
        Window core, map, owners;
        uint32_t version = 0, count = 0, entry = 0, owner = 0;
        int channel = -1;
        *ours = false;
        if (core.open(kCore, 0x3000) && map.open(kMap, 0x8000) && owners.open(kOwners, 0x8000)) {
            version = core.get(0);
            count = core.get(4) & 0x1fff;       // of bus 0, whose channels come first
            for (uint32_t n = 0; version >> 28 == 8 && n < count && n < 0x2000; ++n) {
                const uint32_t word = map.get(4 * n);
                if (!word || (word & 0x1fff) != block_.peripheral) continue;
                const uint32_t who = owners.get(4 * n) & 7;
                BT_LOG("channel %u of bus 0 (entry %08x) is for peripheral %03x and belongs to execution environment %u%s", n, word, block_.peripheral, who,
                       who ? "" : ", ours");
                if (channel >= 0 && (who || !owner)) continue;          // the first one, unless a later one is ours
                channel = int(n), entry = word, owner = who;
            }
        }
        core.close(), map.close(), owners.close();
        if (channel < 0) {
            if (version >> 28 == 8) BT_LOG("PMIC arbiter %08x, %u channels on bus 0: none is for %s", version, count, block_.name);
            else BT_LOG("PMIC arbiter %08x, %u channels on bus 0: not the version 8 that these addresses belong to", version, count);
            return false;
        }
        BT_LOG("PMIC arbiter %08x, %u channels on bus 0: using channel %d (entry %08x, owner %u)", version, count, channel, entry, owner);
        if (!observer_.open(kObservers + 0x20 * uint64_t(channel), 0x20)) return false;
        channel_ = uint32_t(channel);
        *ours = !owner;
        return true;
    }

    // The channel that writes, and only after the block at its other end has said through it that it is the one the observer sees.
    // anyType: for a memory of the PMIC (SDAM), where both channels have to say the same type and nothing more is known.
    bool openOwn(bool anyType = false)
    {
        if (!own_.open(kOwn + 0x200 * uint64_t(channel_), 0x200)) return false;
        const int type = steady(own_, Type), subtype = steady(own_, Subtype);
        if (anyType && type > 0 && type < 0xff && type == steady(observer_, Type) && subtype >= 0 && subtype == steady(observer_, Subtype)) {
            BT_LOG("%s: type %x.%x", block_.name, type, subtype);
            return true;
        }
        if (!anyType && type == block_.type && subtype >= 0 && (block_.subtype < 0 || subtype == block_.subtype)) return true;
        BT_LOG("our own channel says type %x.%x, not %x.%x: nothing is written", type, subtype, block_.type, block_.subtype);
        own_.close();
        return false;
    }
    void close() {observer_.close(), own_.close();}
    bool writable() const {return own_.va != nullptr;}

    bool read(uint8_t reg, uint8_t *value)
    {
        const int now = steady(observer_, reg);
        if (now < 0) return no(now);
        *value = uint8_t(now);
        return true;
    }
    bool write(uint8_t reg, uint8_t value)
    {
        if (!own_.va) return no(-13);
        own_.put(kWriteData, value);
        const int result = transfer(own_, uint32_t(reg) << 4);
        return result >= 0 || no(result);
    }
    void pause(unsigned us)
    {
        if (us < 1000) IODelay(us);
        else IOSleep(us / 1000);
    }

private:
    uint32_t channel_ = 0;
    bool no(int error)
    {
        ++errors;
        last = error;
        return false;
    }
};

}  // namespace baldur_torch

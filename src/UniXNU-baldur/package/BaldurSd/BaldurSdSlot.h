// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// The slot as a whole: a card arrives, is used, rests without power, wakes up, goes. One thread owns it.
#include "BaldurSdCard.h"
#include "BaldurSdSmmu.h"

namespace {

struct Options {
    Wish wish;
    bool dma = true;
};

class Slot {
    Clocks clocks_;
    Pins pins_;
    Requests requests_;
    Host host_{clocks_, pins_, requests_};
    Card card_{host_};
    Stream stream_;
    Tables tables_;
    Options options_;
    bool resting_ = false, measured_ = false;

    // DMA is used only after it has brought the same bytes as this processor did, over more than one descriptor.
    void prove()
    {
        constexpr uint32_t blocks = 96;
        uint8_t *plain = host_.pool.data, *other = plain + host_.pool.bytes / 2;
        if (!stream_.active()) {
            sd_log("next: SMMU");
            sd_flush_log();
            if (!stream_.on(tables_.pa)) {
                sd_log("no DMA: the processor moves the data");
                options_.dma = false;
                return;
            }
            sd_log("bus vote: %s", requests_.path(200000) ? "acknowledged" : "NO ANSWER");
        }
        if (card_.once(0, blocks, plain) != Sd::Ok) return;
        const bool wide = host_.knows64();
        for (unsigned i = 0; i < 2 && !card_.dma; ++i) {
            host_.wideList = i ? !wide : wide;
            memset(other, 0x5a, blocks * 512);
            sd_log("next: DMA with a %u-bit list", host_.wideList ? 64 : 32);
            sd_flush_log();
            card_.dma = true;
            const Sd why = card_.once(0, blocks, other);
            card_.dma = why == Sd::Ok && !memcmp(plain, other, blocks * 512);
            if (card_.dma) break;
            sd_log("DMA does not work this way: %s", why == Sd::Ok ? "other bytes" : word(why));
            (void)fault();
            if (why == Sd::Gone) return;
        }
        if (!card_.dma) {
            sd_log("no DMA: the processor moves the data");
            options_.dma = false;
        }
    }

    bool fault()
    {
        uint64_t address = 0;
        uint32_t status = 0, detail = 0;
        if (!stream_.fault(&address, &status, &detail)) return false;
        sd_log("the SMMU refused the controller %#llx (status %08x, detail %08x)", number(address), status, detail);
        return true;
    }

    void measure()
    {
        const uint32_t blocks = host_.pool.bytes / 512, rounds = card_.dma ? 4 : 1;
        if (card_.sectors < blocks * rounds) return;
        const uint64_t begin = sd_now();
        for (uint32_t i = 0; i < rounds; ++i) {
            if (card_.once(i * blocks, blocks, host_.pool.data) != Sd::Ok) return;
        }
        const uint64_t us = sd_now() - begin + 1;
        sd_log("reads %u KB in %llu ms: %llu KB/s (%s)", blocks * rounds / 2, number(us / 1000), number(uint64_t(blocks) * rounds * 500000 / us),
               card_.dma ? "DMA" : "processor");
    }

    Sd bring()
    {
        Wish wish = options_.wish;
        Sd why = Sd::Power;
        for (unsigned attempt = 0; attempt < 3; ++attempt) {
            if (pins_.gone()) return Sd::Gone;
            if (host_.up()) {
                host_.off();
                sd_pause(200000);                       // until the card has really lost its power
            }
            if (!host_.on()) continue;
            sd_pause(100000);                           // the level shifter and the card start up
            why = card_.identify(wish);
            if (why == Sd::Ok) return why;
            if (why == Sd::Gone || why == Sd::NotForUs) break;
            sd_log("the card does not start, try %u: %s (events %08x)", attempt + 1, word(why), host_.events());
            if (wish.uhs) --wish.uhs;
        }
        host_.off();
        return why;
    }

public:
    const Card &card() const {return card_;}
    bool present() const {return pins_.present();}
    bool gone() const {return pins_.gone();}
    bool resting() const {return resting_;}
    bool lame() const {return card_.lame;}
    bool usesDma() const {return card_.dma;}
    void doze() {host_.doze();}

    // Maps registers, looks, puts the card switch in order. scratch: kDatabaseBytes for the duration of the call.
    bool start(const Options &options, const Pool &pool, const Tables &tables, uint8_t *scratch)
    {
        options_ = options;
        host_.pool = pool;
        tables_ = tables;
        if (!pool.data || !pool.list || !tables.words || !tables.pa) options_.dma = false;
        if (!clocks_.open() || !host_.open()) {
            sd_log("registers cannot be mapped");
            return false;
        }
        clocks_.look();
        if (!requests_.open(scratch)) return false;
        return pins_.open();
    }

    Sd insert()
    {
        card_.readErrors = card_.writeErrors = 0;
        resting_ = false;
        Sd why = bring();
        if (why != Sd::Ok) return why;
        card_.describe();
        if (options_.dma) prove();
        if (pins_.gone()) return Sd::Gone;
        if (!measured_) measure();
        measured_ = true;
        return Sd::Ok;
    }

    // Level 1: a few places, only their checksums.
    void look()
    {
        const struct {uint64_t at; uint32_t blocks;} places[] = {{0, 1}, {0, 8}, {card_.sectors / 2, 8}, {card_.sectors - 1, 1},
                                                               {card_.sectors - 8, 8}};
        for (const auto &place : places) {
            uint32_t sums[2] = {};
            Sd why = Sd::Ok;
            for (uint32_t &sum : sums) {
                why = card_.read(place.at, place.blocks, host_.pool.data);
                if (why != Sd::Ok) break;
                sum = checksum(host_.pool.data, place.blocks * 512);
            }
            sd_log("%u blocks at %llu: %s, checksum %08x%s", place.blocks, number(place.at), word(why), sums[0],
                   why == Sd::Ok && sums[0] != sums[1] ? ", THE SECOND TIME ANOTHER" : "");
            if (why == Sd::Gone) return;
        }
    }

    Sd transfer(bool write, uint64_t lba, uint32_t count, uint8_t *at)
    {
        const Sd why = write ? card_.write(lba, count, at) : card_.read(lba, count, at);
        if (why != Sd::Ok && card_.dma && fault()) {
            sd_log("from now on the processor moves the data");
            card_.dma = false;
        }
        return why;
    }

    Sd flush() {return resting_ ? Sd::Ok : card_.flush();}

    void remove()                                       // off, whatever the card says
    {
        host_.off();
        resting_ = false;
    }

    Sd rest()
    {
        const Sd why = card_.flush();
        if (why != Sd::Ok) return why;
        host_.off();
        resting_ = true;
        return Sd::Ok;
    }

    // The card that rested, or was stuck, from the beginning. Only the very same card counts.
    Sd wake()
    {
        const Card known = card_;
        const bool dma = card_.dma;
        host_.off();
        resting_ = false;
        sd_pause(20000);
        Sd why = bring();
        if (why != Sd::Ok) return why;
        if (!card_.same(known)) {
            host_.off();
            return Sd::Changed;
        }
        card_.dma = dma;
        return Sd::Ok;
    }

    void end()                                          // for good: nothing of the slot reaches memory any more
    {
        remove();
        stream_.off();
    }
};

}  // namespace

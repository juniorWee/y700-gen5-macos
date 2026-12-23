// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// The card: identification, speed, blocks. From the SD Association's physical layer simplified specification.
// A read that fails is repeated, slower the second time. A write that fails is never repeated: it is reported, and the card is brought back to
// a state in which the next command can work.
#include "BaldurSdHost.h"

namespace {

inline uint32_t checksum(const uint8_t *at, uint32_t bytes)     // CRC-32
{
    uint32_t crc = 0xffffffff;
    for (uint32_t i = 0; i < bytes; ++i) {
        crc ^= at[i];
        for (unsigned bit = 0; bit < 8; ++bit) crc = crc >> 1 ^ (crc & 1u ? 0xedb88320u : 0);
    }
    return ~crc;
}

inline uint32_t field(const uint32_t *words, unsigned high, unsigned low)       // bits of a 128-bit register, words[0] the highest
{
    uint32_t value = 0;
    for (unsigned bit = high + 1; bit-- > low;) value = value << 1 | (words[3 - bit / 32] >> (bit % 32) & 1u);
    return value;
}

inline unsigned long long number(uint64_t value) {return value;}               // for %llu

struct Wish {
    unsigned topRate = 2;                               // High Speed: index into kRates, 2 = 37.5 MHz, 3 = 50 MHz
    unsigned uhs = 0;                                   // 0: 3.3 V only, 1: 1.8 V up to 100 MHz, 2: up to 202 MHz with tuning
};

class Card {
    static constexpr uint32_t kErrors = 0xfdf98008, kOfTheLastCommand = 3u << 22, kOutOfRange = 1u << 31, kLocked = 1u << 25;
    static constexpr uint32_t kTrialBlocks = 16;
    Host &host_;
    uint32_t rca_ = 0;
    bool newer_ = false, blocks_ = false;               // answers CMD8; addresses count blocks, not bytes
    unsigned slowest_ = 1;

    Sd send(uint8_t index, uint32_t argument, Reply form, uint32_t *reply = nullptr, const Data *data = nullptr)
    {
        Command command = {index, argument, form};
        const Sd why = host_.run(command, data);
        if (reply) *reply = command.reply[0];
        return why;
    }
    Sd app(uint8_t index, uint32_t argument, Reply form, uint32_t *reply = nullptr, const Data *data = nullptr)
    {
        const Sd why = send(55, rca_, Reply::R1);
        return why == Sd::Ok ? send(index, argument, form, reply, data) : why;
    }
    Sd table(bool special, uint8_t index, uint32_t argument, uint8_t *to, uint32_t bytes)      // a register that comes over the data lines
    {
        const Data data = {to, 1, bytes, false, false};
        uint32_t status = 0;
        const Sd why = special ? app(index, argument, Reply::R1, &status, &data) : send(index, argument, Reply::R1, &status, &data);
        return why == Sd::Ok && (status & kErrors & ~kOfTheLastCommand) ? Sd::Refused : why;
    }

    Sd wakeUp(bool low, bool *switched)                 // to "ready", and to 1.8 V when both sides can
    {
        uint32_t reply = 0;
        Sd why = send(0, 0, Reply::None);
        if (why != Sd::Ok) return why;
        sd_pause(2000);
        why = send(8, 0x1aa, Reply::R7, &reply);
        if (why == Sd::Gone) return why;
        newer_ = why == Sd::Ok;
        if (newer_ && (reply & 0xfff) != 0x1aa) return Sd::BadAnswer;
        if (!newer_) {
            (void)send(0, 0, Reply::None);
            sd_pause(2000);
        }
        rca_ = 0;
        const uint32_t window = 1u << 17 | 1u << 18;    // 2.9 to 3.1 V
        const uint32_t ask = window | (newer_ ? 1u << 30 | 1u << 28 | (low ? 1u << 24 : 0) : 0);      // over 2 GB, full current, 1.8 V
        for (Patience patience(1500000);;) {
            why = app(41, ask, Reply::R3, &reply);
            if (why == Sd::Gone) return why;
            if (why == Sd::Ok && (reply >> 31)) break;
            if (why == Sd::NoAnswer && patience.spent() > 200000 && !newer_) return Sd::NotForUs;     // no SD card answers like this
            if (patience.spent() >= 1500000) return why == Sd::Ok ? Sd::Stuck : why;
            sd_pause(10000);
        }
        if (!(reply & window)) return Sd::NotForUs;
        blocks_ = newer_ && (reply & 1u << 30);
        *switched = false;
        if (low && blocks_ && (reply & 1u << 24)) {
            why = send(11, 0, Reply::R1, &reply);
            if (why != Sd::Ok) return why;
            if (!host_.lower()) return Sd::Power;
            *switched = true;
        }
        return Sd::Ok;
    }

    bool size()
    {
        const unsigned layout = field(csd, 127, 126);
        if (layout == 0) sectors = (uint64_t(field(csd, 73, 62)) + 1) << (field(csd, 49, 47) + 2) << field(csd, 83, 80) >> 9;
        else if (layout == 1) sectors = (uint64_t(field(csd, 69, 48)) + 1) << 10;
        else return false;                              // over 2 TB: other commands
        readOnly = field(csd, 13, 12) != 0;
        return sectors >= 2048;
    }

    void names()
    {
        for (unsigned i = 0; i < 5; ++i) {
            const char c = char(field(cid, 103 - 8 * i, 96 - 8 * i));
            product[i] = c > ' ' && c < 127 ? c : i ? ' ' : '?';
        }
        product[5] = 0;
        for (unsigned i = 5; i-- > 1 && product[i] == ' ';) product[i] = 0;
        kind = !blocks_ ? "SDSC" : sectors <= 32ull << 21 ? "SDHC" : "SDXC";
    }

    // Access mode of the card (function group 1), or its current limit (group 4). answer: what it says it can and what it took.
    Sd choose(bool set, unsigned group, unsigned function, uint8_t *answer)
    {
        const uint32_t shift = 4 * (group - 1);
        return table(false, 6, (set ? 1u << 31 : 0) | (0xffffffu & ~(15u << shift)) | function << shift, answer, 64);
    }

    // The same blocks, as they were read at 25 MHz.
    Sd trial(uint32_t *sum, bool compare)
    {
        for (unsigned round = 0; round < (compare ? 3u : 1u); ++round) {
            const Sd why = move(false, 0, kTrialBlocks, host_.pool.data);
            if (why != Sd::Ok) {
                (void)settle();
                return why;
            }
            const uint32_t now = checksum(host_.pool.data, kTrialBlocks * 512);
            if (!compare) *sum = now;
            else if (now != *sum) return Sd::BadData;
        }
        return Sd::Ok;
    }

    Sd faster(const Wish &wish, bool low)
    {
        uint8_t answer[64] = {};
        uint32_t sum = 0;
        Sd why = host_.clock(1) ? trial(&sum, false) : Sd::Power;       // default speed (SDR12 at 1.8 V): 25 MHz
        if (why != Sd::Ok) return why;
        mode = "25 MHz, 12 MB/s";
        if (!(field(csd, 95, 84) & 1u << 10) || (scr[0] & 15) == 0) return Sd::Ok;      // from before the switch command
        why = choose(false, 1, 0, answer);
        if (why == Sd::Gone) return why;
        if (why != Sd::Ok) return settle();
        const unsigned can = answer[13];
        unsigned function = 0, rate = 0;
        if (low) {
            if (can & 1u << 3) function = 3;            // SDR104, also at 100 MHz: that is how Linux runs this slot
            else if (can & 1u << 2) function = 2;       // SDR50
            else if (can & 1u << 1) function = 1;
            rate = function == 3 && wish.uhs >= 2 ? 6 : function >= 2 ? 5 : function ? wish.topRate : 0;
            const unsigned limits = answer[7];          // 800, 600, 400 mA; without one the card keeps to 200
            for (unsigned limit = 3; function >= 2 && limit; --limit) {
                if (!(limits & 1u << limit)) continue;
                (void)choose(true, 4, limit, answer);
                break;
            }
        } else if (can & 1u << 1) {
            function = 1;
            rate = wish.topRate;
        }
        if (!function) return Sd::Ok;
        why = choose(true, 1, function, answer);
        if (why == Sd::Gone) return why;
        if (why != Sd::Ok || (answer[16] & 15) != function) {
            sd_log("the card does not switch to mode %u (%s, %u)", function, word(why), answer[16] & 15u);
            return why == Sd::Ok ? why : settle();
        }
        sd_pause(1000);
        host_.bus(true, true);
        for (const unsigned first = rate;; --rate) {
            why = host_.clock(rate) ? Sd::Ok : Sd::Power;
            if (why == Sd::Ok && rate != first) why = settle();             // what went wrong at the rate above may have left it anywhere
            if (why == Sd::Ok && kRates[rate].hz > 100000000) {
                const bool tuned = host_.tune([this] {return pattern();});
                why = tuned ? Sd::Ok : Sd::BadData;
            }
            if (why == Sd::Ok) why = trial(&sum, true);
            if (why == Sd::Ok || why == Sd::Gone) break;
            sd_log("%u kHz: %s (%08x)", kRates[rate].hz / 1000, word(why), host_.events());
            if (rate <= 1) return why;
        }
        constexpr const char *kModes[] = {"", "25 MHz, 12 MB/s", "37.5 MHz, 18 MB/s", "50 MHz, 25 MB/s", "75 MHz, 37 MB/s", "100 MHz, 50 MB/s",
                                          "202 MHz, 101 MB/s"};
        mode = kModes[rate];
        return why;
    }

    bool pattern()                                      // CMD19: 64 known bytes
    {
        static constexpr uint8_t kPattern[] = {
            0xff, 0x0f, 0xff, 0x00, 0xff, 0xcc, 0xc3, 0xcc, 0xc3, 0x3c, 0xcc, 0xff, 0xfe, 0xff, 0xfe, 0xef,
            0xff, 0xdf, 0xff, 0xdd, 0xff, 0xfb, 0xff, 0xfb, 0xbf, 0xff, 0x7f, 0xff, 0x77, 0xf7, 0xbd, 0xef,
            0xff, 0xf0, 0xff, 0xf0, 0x0f, 0xfc, 0xcc, 0x3c, 0xcc, 0x33, 0xcc, 0xcf, 0xff, 0xef, 0xff, 0xee,
            0xff, 0xfd, 0xff, 0xfd, 0xdf, 0xff, 0xbf, 0xff, 0xbb, 0xff, 0xf7, 0xff, 0xf7, 0x7f, 0x7b, 0xde};
        uint8_t got[64] = {};
        const Data data = {got, 1, 64, false, false};
        return send(19, 0, Reply::R1, nullptr, &data) == Sd::Ok && !memcmp(got, kPattern, 64);
    }

    // One data command and its end. The caller deals with a failure.
    Sd move(bool write, uint64_t lba, uint32_t count, uint8_t *at)
    {
        const Data data = {at, count, 512, write, dma};
        const uint8_t index = write ? (count > 1 ? 25 : 24) : count > 1 ? 18 : 17;
        uint32_t status = 0;
        Sd why = send(index, uint32_t(blocks_ ? lba : lba * 512), Reply::R1, &status, &data);
        if (why != Sd::Ok) return why;
        if (status & kErrors & ~kOfTheLastCommand) {
            lastStatus = status;
            return Sd::Refused;
        }
        if (count > 1) {
            why = send(12, 0, write ? Reply::R1b : Reply::R1, &status);
            if (why != Sd::Ok) return why;
            if (!write && lba + count == sectors) status &= ~kOutOfRange;       // it had already looked beyond its end
            if (status & kErrors & ~kOfTheLastCommand) {
                lastStatus = status;
                return Sd::Refused;
            }
        }
        return write ? ready(Host::kWriteUs) : Sd::Ok;
    }

    // Until the card has written what it holds and takes the next command. Errors it kept for this question are errors of the last write.
    Sd ready(uint32_t limitUs)
    {
        uint32_t errors = 0;
        unsigned silent = 0;
        for (Patience patience(limitUs);;) {
            uint32_t status = 0;
            const Sd why = send(13, rca_, Reply::R1, &status);
            if (why == Sd::Gone) return why;
            if (why == Sd::Ok) {
                silent = 0;
                errors |= status & kErrors & ~kOfTheLastCommand;
                if ((status & 1u << 8) && ((status >> 9) & 15) == 4) break;                    // ready, "transfer"
                if (((status >> 9) & 15) == 5 || ((status >> 9) & 15) == 6) return Sd::Stuck;   // still in the middle of a data command
            } else if (++silent == 5) {
                return why;
            }
            if (!patience.step()) return Sd::Stuck;
        }
        if (!errors) return Sd::Ok;
        lastStatus = errors;
        return Sd::Refused;
    }

public:
    uint32_t cid[4] = {}, csd[4] = {}, lastStatus = 0;
    uint8_t scr[8] = {};
    uint64_t sectors = 0;
    bool readOnly = false, dma = false;
    bool lame = false;                                  // it did not come back to "transfer" after an error
    char product[6] = {};
    const char *kind = "", *mode = "";
    uint32_t readErrors = 0, writeErrors = 0;

    explicit Card(Host &host) : host_(host) {}

    Sd identify(const Wish &wish)
    {
        bool low = false;
        sectors = 0;
        dma = lame = false;
        host_.bus(false, false);
        Sd why = wakeUp(wish.uhs != 0, &low);
        if (why != Sd::Ok) return why;
        Command number = {2, 0, Reply::R2};
        if ((why = host_.run(number)) != Sd::Ok) return why;
        memcpy(cid, number.reply, sizeof cid);
        uint32_t reply = 0;
        for (unsigned i = 0; i < 3 && !rca_; ++i) {
            if ((why = send(3, 0, Reply::R6, &reply)) != Sd::Ok) return why;
            rca_ = reply & 0xffff0000u;
        }
        if (!rca_) return Sd::BadAnswer;
        Command sizes = {9, rca_, Reply::R2};
        if ((why = host_.run(sizes)) != Sd::Ok) return why;
        memcpy(csd, sizes.reply, sizeof csd);
        if (!size()) return Sd::NotForUs;
        names();
        uint32_t status = 0;
        if ((why = send(7, rca_, Reply::R1b, &status)) != Sd::Ok) return why;
        if (status & kLocked) {
            sd_log("the card is locked with a password");
            return Sd::NotForUs;
        }
        if (!blocks_ && (why = send(16, 512, Reply::R1)) != Sd::Ok) return why;
        if ((why = table(true, 51, 0, scr, 8)) != Sd::Ok) return why;
        if (scr[1] & 4) {
            (void)app(42, 0, Reply::R1);                // its pull-up on the fourth data line off
            if ((why = app(6, 2, Reply::R1, &status)) != Sd::Ok) return why;
            if (status & kErrors & ~kOfTheLastCommand) return Sd::Refused;
            host_.bus(true, false);
        }
        slowest_ = 1;
        why = faster(wish, low);
        return why == Sd::Ok ? ready(Host::kWriteUs) : why;
    }

    void describe()
    {
        uint8_t state[64] = {};
        const bool more = table(true, 13, 0, state, 64) == Sd::Ok;
        if (!more) (void)settle();
        constexpr uint8_t kClasses[] = {0, 2, 4, 6, 10};
        sd_log("card: %s \"%s\" maker %02x, made %u-%02u, %llu blocks (%llu MB)%s, %s, %s; class %u U%u V%u A%u", kind, product,
               field(cid, 127, 120), 2000 + field(cid, 19, 12), field(cid, 11, 8), number(sectors), number(sectors / 2048),
               readOnly ? ", write-protected" : "", host_.lowSignals() ? "1.8 V" : "3.3 V", mode, state[8] < 5 ? kClasses[state[8]] : 0,
               state[14] >> 4, state[15], state[21] & 15);
    }

    bool same(const Card &other) const
    {
        return !memcmp(cid, other.cid, sizeof cid) && !memcmp(csd, other.csd, sizeof csd) && sectors == other.sectors;
    }

    // Ends whatever the card is doing.
    Sd settle()
    {
        (void)host_.recover();
        Sd why = Sd::Stuck;
        for (unsigned i = 0; i < 3; ++i) {
            (void)send(12, 0, Reply::R1);               // refused when nothing is to be stopped
            why = ready(Host::kWriteUs);
            if (why == Sd::Refused) why = ready(Host::kWriteUs);        // the errors were of what failed, and are read by now
            if (why == Sd::Ok || why == Sd::Gone) break;
        }
        lame = why != Sd::Ok;
        return why;
    }

    void slower()
    {
        const unsigned rate = host_.rateIndex();
        if (rate <= slowest_) return;
        if (host_.clock(rate - 1)) sd_log("after errors the card runs at %u kHz", kRates[rate - 1].hz / 1000);
    }

    Sd read(uint64_t lba, uint32_t count, uint8_t *at)
    {
        for (unsigned attempt = 0;; ++attempt) {
            const Sd why = move(false, lba, count, at);
            if (why == Sd::Ok || why == Sd::Gone || why == Sd::Power) return why;
            ++readErrors;
            if (readErrors <= 20) {
                sd_log("read of %u blocks at %llu: %s (events %08x, card %08x)%s", count, number(lba), word(why), host_.events(), lastStatus,
                       attempt < 2 ? ", again" : "");
            }
            const Sd after = settle();
            if (after != Sd::Ok) return after;
            if (attempt == 2) return why;
            if (attempt == 1 && why != Sd::Refused) slower();
        }
    }

    Sd write(uint64_t lba, uint32_t count, uint8_t *at)
    {
        const Sd why = move(true, lba, count, at);
        if (why == Sd::Ok || why == Sd::Gone || why == Sd::Power) return why;
        ++writeErrors;
        if (writeErrors <= 20) {
            sd_log("WRITE of %u blocks at %llu FAILED: %s (events %08x, card %08x)", count, number(lba), word(why), host_.events(), lastStatus);
        }
        const Sd after = settle();
        if (after == Sd::Gone) return after;            // the plain reason: it was pulled
        if (after == Sd::Ok && (why == Sd::BadData || why == Sd::BadAnswer)) slower();
        return why;
    }

    Sd once(uint64_t lba, uint32_t count, uint8_t *at)  // one try, for a way that is not proven yet
    {
        const Sd why = move(false, lba, count, at);
        if (why != Sd::Ok) (void)settle();
        return why;
    }

    Sd flush() {return ready(5000000);}                 // its write cache, if it has one, is never switched on
};

}  // namespace

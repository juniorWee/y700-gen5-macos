// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// The hardware of the card slot, as far as the driver can tell: clock controller, pads, requests to the power firmware, SMMU, SD host controller
// with Qualcomm's additions, and a card. Time is simulated. What would stop the tablet, or harm a card, ends the test.
#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <random>
#include <string>
#include <vector>

#define BALDUR_SD_MODEL 1
bool sd_model_quiet = true;
#include "../BaldurSdWork.h"
extern "C" {volatile uint32_t sm8750_rpmh_drv2_owner;}

inline std::string what;                                // the test that runs

[[noreturn]] inline void die(const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    fflush(stdout);
    fprintf(stderr, "FAILED in \"%s\": ", what.c_str());
    vfprintf(stderr, format, arguments);
    fprintf(stderr, "\n");
    va_end(arguments);
    abort();
}

struct CardKind {
    const char *name = "SDXC";
    uint64_t sectors = 0;                               // a multiple of 1024
    bool newer = true, blocks = true, highSpeed = true, uhs = true, sdr104 = true, locked = false, writeProtected = false, mmc = false;
    bool switchFails = false;                           // says yes to 1.8 V and then does not come up
    uint32_t goodHz = 208000000;                        // above this, data arrives damaged
    uint32_t serial = 1;
};

struct Faults {                                         // one in so many; 0 never
    unsigned readCrc = 0, writeCrc = 0, noAnswer = 0, stuckBusy = 0, cardError = 0, silent = 0;
};

struct SdCard {
    enum State {Idle, Ready, Ident, Stby, Tran, Sending, Receiving, Programming} state = Idle;
    CardKind kind;
    std::vector<uint8_t> disk;
    uint32_t rca = 0, status = 0, late = 0;             // late: errors it knows only when the block is really written, after CMD12
    bool low = false, wide = false, app = false, wantsLow = false, lowReady = false;
    unsigned mode = 0, limit = 0;
    uint64_t readyAt = 0, busyUntil = 0, askedAt = 0;
    uint64_t lba = 0;
    unsigned written = 0, writeCommands = 0, commands = 0;
    std::vector<uint8_t> table;                         // a register that goes out over the data lines
    explicit SdCard(const CardKind &k) : kind(k), disk(k.sectors * 512) {}

    void reset()
    {
        state = Idle;
        rca = status = late = 0;
        low = wide = app = wantsLow = lowReady = false;
        mode = limit = 0;
        busyUntil = readyAt = 0;
        table.clear();
    }
    uint32_t top() const                                // the fastest clock the card allows now
    {
        if (state < Stby) return 400000;
        constexpr uint32_t kLow[] = {25000000, 50000000, 100000000, 208000000};
        return low ? kLow[mode & 3] : mode ? 50000000 : 25000000;
    }
    static void bits(uint32_t *words, unsigned high, unsigned lowest, uint32_t value)
    {
        for (unsigned bit = lowest; bit <= high; ++bit, value >>= 1)
            if (value & 1) words[3 - bit / 32] |= 1u << (bit % 32);
    }
    void cid(uint32_t *w) const
    {
        memset(w, 0, 16);
        bits(w, 127, 120, 0x1b);
        const char *product = "MODEL";
        for (unsigned i = 0; i < 5; ++i) bits(w, 103 - 8 * i, 96 - 8 * i, uint8_t(product[i]));
        bits(w, 55, 24, kind.serial);
        bits(w, 19, 12, 24);
        bits(w, 11, 8, 7);
    }
    void csd(uint32_t *w) const
    {
        memset(w, 0, 16);
        bits(w, 95, 84, kind.highSpeed ? 0x5b5 : 0x1b5);
        if (kind.blocks) {
            bits(w, 127, 126, 1);
            bits(w, 69, 48, uint32_t(kind.sectors / 1024 - 1));
            bits(w, 83, 80, 9);
        } else {
            bits(w, 83, 80, 9);
            bits(w, 49, 47, 7);                         // 512 blocks a step
            bits(w, 73, 62, uint32_t(kind.sectors / 512 - 1));
        }
        if (kind.writeProtected) bits(w, 13, 13, 1);
    }
};

struct Machine {
    // ---- time
    std::atomic<uint64_t> now{1000};
    std::multimap<uint64_t, std::function<void()>> events;
    std::mt19937_64 random{1};
    bool lucky(unsigned oneIn) {return oneIn && random() % oneIn == 0;}
    void advance(uint64_t us)
    {
        const uint64_t until = now + us;
        while (!events.empty() && events.begin()->first <= until) {
            auto first = events.begin();
            now = std::max(now.load(), first->first);
            const auto act = first->second;
            events.erase(first);
            act();
        }
        now = until;
    }
    void later(uint64_t us, std::function<void()> act) {events.emplace(now + us, std::move(act));}

    // ---- memory macOS owns
    static constexpr uint64_t kDram = 0x880000000;
    std::vector<uint8_t> dram = std::vector<uint8_t>(0x400000 + 4096);
    uint8_t *base() {return reinterpret_cast<uint8_t *>((reinterpret_cast<uintptr_t>(dram.data()) + 4095) & ~uintptr_t(4095));}
    // From 1 MiB on the pages lie in another order than the processor sees them.
    std::vector<uint32_t> order;
    uint8_t *physical(uint64_t pa, uint32_t bytes)
    {
        if (pa < kDram || pa + bytes > kDram + 0x400000 || (pa & 4095) + bytes > 4096) return nullptr;
        const uint32_t page = uint32_t((pa - kDram) >> 12);
        return base() + (page < 256 ? page : order[page - 256]) * 4096ull + (pa & 4095);
    }
    uint64_t address(const uint8_t *at)
    {
        const uint32_t page = uint32_t((at - base()) >> 12);
        if (page < 256) return kDram + (at - base());
        for (uint32_t i = 0; i < order.size(); ++i) if (order[i] == page) return kDram + (256ull + i) * 4096 + ((at - base()) & 4095);
        die("no such page");
    }

    // ---- faults of the surroundings
    bool clockDead = false, sourceStuck = false, firmwareSilent = false, slotTaken = false, smmuRefuses = false, wide64Broken = false,
         wide32Broken = false, controllerForeign = false, noPowerQuestion = false;
    Faults faults;
    bool abilities64 = true;

    // ---- clock controller
    std::map<uint32_t, uint32_t> gcc{{0x114004, 1u << 31}, {0x114014, 1u << 31}, {0x15a020, 0}, {0x152020, 1}};
    uint32_t cardHz = 0, config = 0;
    bool clocked() {return !(gcc[0x114004] >> 31) && !(gcc[0x114014] >> 31) && !(gcc[0x114000] & 1);}
    void source()
    {
        const uint32_t cfg = gcc[0x114020], from = cfg >> 8 & 7, half = cfg & 31;
        const uint64_t in = from == 0 ? 19200000 : from == 6 ? 300000000 : from == 2 ? 808000000 : 0;
        if (!in) die("clock source %u", from);
        uint64_t hz = in * 2 / (half + 1);
        if ((cfg >> 12 & 3) == 2) {
            const uint32_t m = gcc[0x114024], n = (~gcc[0x114028] & 0xff) + m;
            if ((~gcc[0x11402c] & 0xff) != n) die("clock duty: n %u", n);
            hz = hz * m / n;
        }
        cardHz = uint32_t(hz);
    }

    // ---- pads and the card switch
    uint32_t detectPin = 0x1, pads = 0;                 // found with a pull-down
    SdCard *card = nullptr;
    bool dead = false;                                  // pulled in the middle

    // ---- power firmware
    std::vector<uint32_t> rsc = std::vector<uint32_t>(0x4000);
    struct Rail {uint32_t millivolts = 0, on = 1, mode = 0; uint64_t since = 0;} cardRail, signalRail;      // found on
    uint32_t busVote = 0;
    unsigned requests = 0;
    std::vector<uint8_t> database = std::vector<uint8_t>(0x20000);
    static constexpr uint32_t kCardRail = 0x40900, kSignalRail = 0x40800, kBusAddress = 0x50030;

    void makeDatabase()
    {
        auto put16 = [this](size_t at, uint32_t v) {database[at] = uint8_t(v); database[at + 1] = uint8_t(v >> 8);};
        auto put32 = [&](size_t at, uint32_t v) {put16(at, v & 0xffff); put16(at + 2, v >> 16);};
        put32(4, 0x0c0330db);
        put16(8, 4);
        put16(10, 0);
        put16(12, 24 * 3);
        put16(14, 3);
        const struct {const char *name; uint32_t address, bytes, at;} rows[] = {
            {"L8B_E0", kSignalRail, 0, 0}, {"L9B_E0", kCardRail, 0, 0}, {"SN3", kBusAddress, 8, 0}};
        for (unsigned i = 0; i < 3; ++i) {
            const size_t e = 144 + 24 * i;
            memcpy(&database[e], rows[i].name, strlen(rows[i].name));
            put32(e + 16, rows[i].address);
            put16(e + 20, rows[i].bytes);
            put16(e + 22, rows[i].at);
        }
        put32(144 + 72, 1000000);
        put16(144 + 76, 16);
    }
    bool powered() const {return cardRail.on && cardRail.millivolts >= 2700;}
    void request(uint32_t address, uint32_t value)
    {
        ++requests;
        if (address == kBusAddress) {
            busVote = value;
            return;
        }
        Rail *rail = (address & ~15u) == kCardRail ? &cardRail : (address & ~15u) == kSignalRail ? &signalRail : nullptr;
        if (!rail) die("request to %08x, which is not the slot's", address);
        const bool was = powered();
        const Rail before = *rail;
        switch (address & 15) {
        case 0: rail->millivolts = value; break;
        case 4: rail->on = value; break;
        case 8: rail->mode = value; break;
        default: die("request to %08x", address);
        }
        if (rail == &cardRail && value && !(address & 15) && (value < 2950 || value > 2960)) die("card supply of %u mV", value);
        if (rail == &signalRail && value && !(address & 15) && value != 1800 && value != 2960) die("signal supply of %u mV", value);
        if (rail == &cardRail && !cardRail.on && before.on && signalRail.on && signalRail.millivolts)
            die("card supply off while the signal lines have power");
        if (powered() != was) {
            if (powered()) {
                if (card && now - cardRail.since > 1000) card->reset();     // long enough without power
                if (card) card->readyAt = now + 45000;
            }
            cardRail.since = now;
        }
        if (rail == &signalRail && (address & 15) != 8 && card && card->low && powered() && signalRail.on && signalRail.millivolts > 2000)
            die("3 V on the lines of a card at 1.8 V");
    }

    // ---- SMMU
    std::vector<uint32_t> smmu = std::vector<uint32_t>(0x40000);
    unsigned smmuWrites = 0;
    void makeSmmu()
    {
        smmu[0x20 / 4] = 0x60;
        smmu[0x24 / 4] = 6u << 28 | 64;
        for (unsigned i = 0; i < 20; ++i) {
            smmu[(0x800 + 4 * i) / 4] = 1u << 31 | 0x800 + i;
            smmu[(0xc00 + 4 * i) / 4] = i & 7;
        }
        for (unsigned b = 0; b < 8; ++b) smmu[(0x80000 + b * 0x1000) / 4] = 1;
    }
    uint64_t translate(uint32_t at)
    {
        for (unsigned i = 0; i < 0x60; ++i) {
            const uint32_t smr = smmu[(0x800 + 4 * i) / 4];
            if (!(smr >> 31) || ((smr ^ 0x540) & 0x7fff & ~(smr >> 16 & 0x7fff))) continue;
            const uint32_t to = smmu[(0xc00 + 4 * i) / 4];
            if (to >> 16 & 3) return 0;
            const uint32_t bank = (0x80000 + (to & 0xff) * 0x1000) / 4;
            if (!(smmu[bank] & 1)) return 0;
            uint64_t table = (uint64_t(smmu[bank + 9]) << 32 | smmu[bank + 8]) & 0xfffffff000ull;
            const unsigned index[] = {at >> 30, at >> 21 & 511, at >> 12 & 511};
            for (unsigned level = 0; level < 3; ++level) {
                const uint8_t *from = physical(table + 8 * index[level], 8);
                uint64_t entry = 0;
                if (from) memcpy(&entry, from, 8);
                if ((entry & 3) != 3) {
                    smmu[bank + 0x58 / 4] = 2;
                    smmu[bank + 0x60 / 4] = at;
                    return 0;
                }
                if (level == 2 && (entry & 0xfff) != (1u << 11 | 1u << 10 | 3u << 8 | 1u << 6 | 3u))
                    die("page entry %llx", static_cast<unsigned long long>(entry));
                table = entry & 0xfffffff000ull;
            }
            return table | (at & 0xfff);
        }
        return 0;
    }

    // ---- the controller
    uint8_t hc[0x1000] = {};
    uint32_t get(uint32_t at) const {uint32_t v; memcpy(&v, hc + at, 4); return v;}
    void put(uint32_t at, uint32_t v) {memcpy(hc + at, &v, 4);}
    bool commandBusy = false, dataBusy = false;
    uint64_t dataTicket = 0, commandTicket = 0;
    struct Move {
        bool active = false, write = false, dma = false, open = false;
        uint32_t blocks = 0, bytes = 0, block = 0, word = 0, inPiece = 0;
        std::vector<uint8_t> buffer;
        std::vector<std::pair<uint32_t, uint32_t>> list;
        size_t piece = 0;
    } move;
    bool answered = true;                               // the question about power
    unsigned accesses = 0;

    bool sdClock() const {return (hc[0x2c] & 5) == 5;}
    void coreReset()
    {
        memset(hc, 0, sizeof hc);
        put(0x40, 0x3c0c8 << 8 | (abilities64 ? 1u << 28 : 0) | 1u << 21);
        put(0x318, controllerForeign ? 0 : 0x10000071);
        put(0x200, 0x6000642c);
        put(0x20c, 0xa9c);
        hc[0xfe] = 2;
        stopData();
        ++commandTicket;
        commandBusy = false;
        answered = true;
    }
    void stopData()
    {
        ++dataTicket;
        dataBusy = false;
        move = Move();
    }
    void raise(uint32_t bits)
    {
        const uint32_t on = get(0x34);
        bits &= on;
        if (bits & 0xffff0000u) bits |= 1u << 15;
        put(0x30, get(0x30) | bits);
    }
    void askPower(uint32_t bits)
    {
        if (noPowerQuestion) return;
        put(0x240, get(0x240) | bits);
        answered = false;
    }
    bool gone() const {return !card || dead;}

    // One descriptor list, as the controller reads it.
    bool readList(bool wide)
    {
        uint32_t at = get(0x58);
        if (at & 7 && !wide) die("list at %08x", at);
        uint64_t total = 0;
        for (unsigned n = 0; n < 400; ++n, at += wide ? 12 : 8) {
            const uint64_t pa = translate(at);
            const uint8_t *from = pa ? physical(pa, 12) : nullptr;
            if (!from) return false;
            uint32_t w[3] = {};
            memcpy(w, from, wide ? 12 : 8);
            if ((w[0] & 0x31) != 0x21) return false;
            if (w[2]) return false;
            const uint32_t bytes = w[0] >> 16 ? w[0] >> 16 : 65536;
            if (w[1] & 3) return false;
            move.list.push_back({w[1], bytes});
            total += bytes;
            if (w[0] & 2) return total == uint64_t(move.blocks) * move.bytes;
        }
        return false;
    }
    bool dmaBlock(uint8_t *block)
    {
        for (uint32_t done = 0; done < move.bytes;) {
            if (move.piece >= move.list.size()) return false;
            auto &[at, bytes] = move.list[move.piece];
            const uint32_t here = at + move.inPiece;
            uint32_t part = std::min({move.bytes - done, bytes - move.inPiece, 4096 - (here & 4095)});
            const uint64_t pa = translate(here);
            uint8_t *memory = pa ? physical(pa, part) : nullptr;
            if (!memory) return false;
            if (move.write) memcpy(block + done, memory, part);
            else memcpy(memory, block + done, part);
            done += part;
            move.inPiece += part;
            if (move.inPiece == bytes) {
                ++move.piece;
                move.inPiece = 0;
            }
        }
        return true;
    }
    uint64_t blockUs() const {return uint64_t(move.bytes * 8 / (hc[0x28] & 2 ? 4 : 1) + 24) * 1000000 / std::max(1u, cardHz) + 1;}

    bool damaged(bool write)                            // clock over what card and lines can do
    {
        if (cardHz > card->kind.goodHz || cardHz > card->top() * 101ull / 100) return true;
        if (((hc[0x28] >> 1) & 1) != card->wide) return true;
        if (cardHz > 100000000) {
            const uint32_t dll = get(0x200);
            constexpr uint8_t kGrey[] = {0, 1, 3, 2, 6, 7, 5, 4, 0xc, 0xd, 0xf, 0xe, 0xa, 0xb, 9, 8};
            unsigned phase = 0;
            while (kGrey[phase] != (dll >> 20 & 15)) ++phase;
            if (!(read(0x208, 4) & 128) || !(dll & 1u << 18) || (!write && (phase < 5 || phase > 11))) return true;
        } else if (hc[0x3e] & 7) {
            return true;
        }
        return lucky(write ? faults.writeCrc : faults.readCrc);
    }

    void endData()
    {
        const uint64_t ticket = dataTicket;
        const uint64_t busy = move.write && card->busyUntil > now ? card->busyUntil - now : 0;
        later(busy + 1, [this, ticket] {
            if (ticket != dataTicket) return;
            dataBusy = false;
            move.active = false;
            raise(2);
        });
    }

    // The next block, one piece of time each.
    void step()
    {
        const uint64_t ticket = dataTicket;
        const uint64_t busy = move.write && card && card->busyUntil > now ? card->busyUntil - now : 0;     // no room for another block yet
        later(busy + blockUs() + (move.block ? 0 : 100), [this, ticket] {
            if (ticket != dataTicket || !move.active) return;
            if (gone() || card->state != (move.write ? SdCard::Receiving : SdCard::Sending)) return;        // silence
            if (lucky(faults.silent)) return;
            uint8_t block[512] = {};
            if (move.write) {
                if (move.dma && !dmaBlock(block)) {
                    raise(1u << 25);
                    return;
                }
                if (!move.dma) memcpy(block, move.buffer.data(), move.bytes);
                if (damaged(true)) {
                    raise(1u << 21);                    // the card says that the checksum is wrong and does not write it
                    return;
                }
                if (card->lba >= card->kind.sectors) die("write behind the end");
                if (lucky(faults.cardError)) (random() % 2 ? card->late : card->status) |= 1u << 19;      // it could not write the block, and says so only when asked
                else memcpy(&card->disk[card->lba * 512], block, 512);
                ++card->lba;
                ++card->written;
                card->busyUntil = now + (random() % 200 ? 20 : 30000);
                if (lucky(faults.stuckBusy)) card->busyUntil = now + 20000000;
            } else {
                const bool table = !card->table.empty();
                if (table && card->table.size() != move.bytes) die("a register of %zu bytes, %u wanted", card->table.size(), move.bytes);
                if (table) memcpy(block, card->table.data(), move.bytes);
                else if (card->lba >= card->kind.sectors) die("read behind the end");
                else memcpy(block, &card->disk[card->lba++ * 512], 512);
                if (move.blocks == 1) card->state = SdCard::Tran;       // whatever arrives: the card has sent it
                card->table.clear();
                if (damaged(false)) {
                    raise(1u << 21);
                    return;
                }
                if (move.dma && !dmaBlock(block)) {
                    raise(1u << 25);
                    return;
                }
                if (!move.dma) {
                    move.buffer.assign(block, block + move.bytes);
                    move.word = 0;
                    move.open = true;
                    raise(32);
                }
            }
            ++move.block;
            hc[6] = uint8_t(move.blocks - move.block);
            hc[7] = uint8_t((move.blocks - move.block) >> 8);
            const bool last = move.block == move.blocks;
            if (last && !move.write) {
                if (move.dma) endData();
            } else if (last) {
                if (move.blocks == 1) card->state = SdCard::Tran;
                endData();
            } else if (move.dma) {
                step();
            } else if (move.write) {
                openForWriting();
            }
        });
    }
    void openForWriting()
    {
        move.buffer.assign(512, 0);
        move.word = 0;
        move.open = true;
        raise(16);
    }

    void startData(bool dma)
    {
        const uint32_t size = get(4);
        const uint16_t mode = uint16_t(get(0xc));
        const uint64_t ticket = ++dataTicket;
        (void)ticket;
        move = Move();
        move.active = true;
        move.write = !(mode & 16);
        move.dma = dma;
        move.bytes = size & 0xfff;
        move.blocks = size >> 16;
        dataBusy = true;
        if (!move.blocks || move.bytes > 512 || (move.blocks > 1) != bool(mode & 32) || (move.blocks > 1 && !(mode & 2)))
            die("data command %04x %08x", mode, size);
        if (dma) {
            const unsigned select = hc[0x28] >> 3 & 3;
            if (select != 2 && select != 3) die("DMA kind %u", select);
            if ((select == 3 && wide64Broken) || (select == 2 && wide32Broken) || !readList(select == 3)) {
                later(5, [this] {raise(1u << 25);});
                return;
            }
        }
        if (move.write && !dma) openForWriting();
        else step();
    }

    // The card's side of a command. false: it stays silent.
    bool answer(uint8_t index, uint32_t argument, uint32_t *reply, bool *busy, bool *data)
    {
        SdCard &c = *card;
        if (c.busyUntil && c.busyUntil <= now) {
            c.busyUntil = 0;
            if (c.state == SdCard::Programming) c.state = SdCard::Tran;
        }
        ++c.commands;
        const bool app = c.app;
        c.app = false;
        const bool lowNow = signalRail.on && signalRail.millivolts < 2000;
        if (!powered() || now < c.readyAt || !signalRail.on || lowNow != c.low) return false;
        if (c.kind.mmc) return false;
        if (cardHz > c.top() * 101ull / 100 && c.state < SdCard::Tran) die("%u Hz for a card in state %u", cardHz, unsigned(c.state));
        if (now - c.readyAt < 0) return false;
        const uint32_t was = unsigned(c.state) + (c.state == SdCard::Programming ? 0 : 0);
        constexpr uint8_t kCode[] = {0, 1, 2, 3, 4, 5, 6, 7};
        auto r1 = [&](bool ready = true) {
            reply[0] = c.status | uint32_t(kCode[was]) << 9 | (ready && !c.busyUntil ? 256 : 0) | (app || index == 55 ? 32 : 0) |
                (c.kind.locked ? 1u << 25 : 0);
            c.status = 0;
            return true;
        };
        auto illegal = [&] {
            c.status |= 1u << 22;
            return false;
        };
        const bool tran = c.state == SdCard::Tran;
        if (app) {
            switch (index) {
            case 41:
                if (c.state != SdCard::Idle) return illegal();
                if (!(argument & 0xff8000)) {
                    reply[0] = 0xff8000;
                    return true;
                }
                if (!c.askedAt || now - c.askedAt > 2000000) c.askedAt = now;
                if (c.kind.blocks && !(argument & 1u << 30)) {
                    reply[0] = 0xff8000;
                    return true;
                }
                if (now - c.askedAt < 60000) {
                    reply[0] = 0xff8000;
                    return true;
                }
                c.wantsLow = c.kind.uhs && (argument & 1u << 24);
                reply[0] = 1u << 31 | (c.kind.blocks ? 1u << 30 : 0) | (c.wantsLow ? 1u << 24 : 0) | 0xff8000;
                c.state = SdCard::Ready;
                c.askedAt = 0;
                return true;
            case 6:
                if (!tran) return illegal();
                c.wide = argument == 2;
                return r1();
            case 42: return tran ? r1() : illegal();
            case 51:
                if (!tran) return illegal();
                c.table = {uint8_t(c.kind.highSpeed ? 2 : 0), 0x35, 0x80, 0, 0, 0, 0, 0};
                *data = true;
                c.state = SdCard::Sending;
                return r1();
            case 13:
                if (!tran) return illegal();
                c.table.assign(64, 0);
                c.table[0] = 0x80;
                c.table[8] = 4;
                c.table[14] = 0x30;
                c.table[15] = 30;
                c.table[21] = 1;
                *data = true;
                c.state = SdCard::Sending;
                return r1();
            default: break;
            }
        }
        switch (index) {
        case 0:
            c.state = SdCard::Idle;
            c.mode = 0;
            c.wide = false;
            return true;
        case 8:
            if (!c.kind.newer) return illegal();
            reply[0] = argument & 0xfff;
            return true;
        case 55:
            if (c.state >= SdCard::Stby && argument != c.rca) return false;
            c.app = true;
            return r1();
        case 11:
            if (c.state != SdCard::Ready || !c.wantsLow) return illegal();
            c.low = true;                               // it will not talk at 3 V any more
            c.lowReady = false;
            return r1();
        case 2:
            if (c.state != SdCard::Ready) return illegal();
            c.cid(reply);
            c.state = SdCard::Ident;
            return true;
        case 3:
            if (c.state != SdCard::Ident && c.state != SdCard::Stby) return illegal();
            c.rca = uint32_t(random() % 0xffff + 1) << 16;
            c.state = SdCard::Stby;
            reply[0] = c.rca | 0x700;
            return true;
        case 9:
            if (c.state != SdCard::Stby || argument != c.rca) return illegal();
            c.csd(reply);
            return true;
        case 7:
            if (argument != c.rca) {
                if (c.state >= SdCard::Tran) c.state = SdCard::Stby;
                return false;
            }
            if (c.state != SdCard::Stby) return illegal();
            c.state = SdCard::Tran;
            *busy = true;
            c.busyUntil = now + 100;
            return r1();
        case 6: {
            if (!tran || !c.kind.highSpeed) return illegal();
            c.table.assign(64, 0);
            c.table[13] = uint8_t(1 | 2 | (c.low ? 4 | (c.kind.sdr104 ? 8 : 0) : 0));
            c.table[7] = 0x0f;
            const unsigned wanted = argument & 15, current = argument >> 12 & 15;
            const bool can = wanted == 15 || (wanted < 4 && (c.table[13] >> wanted & 1));
            c.table[16] = uint8_t(can ? (wanted == 15 ? c.mode : wanted) : 15);
            c.table[15] = uint8_t((current == 15 ? c.limit : current) << 4);
            if (argument >> 31 && can && wanted != 15) c.mode = wanted;
            if (argument >> 31 && current != 15) c.limit = current;
            *data = true;
            c.state = SdCard::Sending;
            return r1();
        }
        case 13:
            if (argument != c.rca) return false;
            c.status |= c.late;
            c.late = 0;
            return r1();
        case 16: return tran && argument == 512 ? r1() : illegal();
        case 19: {
            if (!tran || !c.low) return illegal();
            static const uint8_t pattern[] = {
                0xff, 0x0f, 0xff, 0x00, 0xff, 0xcc, 0xc3, 0xcc, 0xc3, 0x3c, 0xcc, 0xff, 0xfe, 0xff, 0xfe, 0xef, 0xff, 0xdf, 0xff, 0xdd, 0xff, 0xfb,
                0xff, 0xfb, 0xbf, 0xff, 0x7f, 0xff, 0x77, 0xf7, 0xbd, 0xef, 0xff, 0xf0, 0xff, 0xf0, 0x0f, 0xfc, 0xcc, 0x3c, 0xcc, 0x33, 0xcc, 0xcf,
                0xff, 0xef, 0xff, 0xee, 0xff, 0xfd, 0xff, 0xfd, 0xdf, 0xff, 0xbf, 0xff, 0xbb, 0xff, 0xf7, 0xff, 0xf7, 0x7f, 0x7b, 0xde};
            c.table.assign(pattern, pattern + 64);
            *data = true;
            c.state = SdCard::Sending;
            return r1();
        }
        case 12:
            if (c.state != SdCard::Sending && c.state != SdCard::Receiving) return illegal();
            if (c.state == SdCard::Sending && c.table.empty() && c.lba >= c.kind.sectors) c.status |= 1u << 31;     // it looked beyond the end
            c.table.clear();
            r1(false);
            c.state = c.state == SdCard::Receiving && c.busyUntil > now ? SdCard::Programming : SdCard::Tran;
            *busy = true;
            return true;
        case 17: case 18: case 24: case 25: {
            if (!tran || c.busyUntil > now) return illegal();
            const bool write = index >= 24;
            const uint64_t lba = c.kind.blocks ? argument : argument / 512;
            if (!c.kind.blocks && argument % 512) die("byte address %u", argument);
            if (lba >= c.kind.sectors) die("command %u at block %llu, behind the end", index, static_cast<unsigned long long>(lba));
            if (write) {
                ++c.writeCommands;
                if (c.kind.writeProtected) die("a write to a protected card");
            }
            c.lba = lba;
            c.table.clear();
            *data = true;
            const bool said = r1();
            c.state = write ? SdCard::Receiving : SdCard::Sending;
            return said;
        }
        default: return illegal();
        }
    }

    void command(uint16_t word)
    {
        const uint8_t index = uint8_t(word >> 8 & 63);
        const uint32_t argument = get(8);
        if (commandBusy) die("CMD%u while a command is on its way", index);
        if (dataBusy && (word & 32)) die("CMD%u with data while data is on its way", index);
        if (!sdClock()) die("CMD%u without a clock", index);
        if (!answered) die("CMD%u before the question about power is answered", index);
        if (!(hc[0x29] & 1)) die("CMD%u without bus power", index);
        commandBusy = true;
        const uint64_t ticket = ++commandTicket;
        later(uint64_t(word & 3 ? 120 : 60) * 1000000 / std::max(1u, cardHz) + 2, [this, ticket, index, argument, word] {
            if (ticket != commandTicket) return;
            commandBusy = false;
            uint32_t reply[4] = {};
            bool busy = false, data = false;
            const bool said = !gone() && !lucky(faults.noAnswer) && answer(index, argument, reply, &busy, &data);
            if ((word & 3) == 0) {
                raise(1);
                return;
            }
            if (!said) {
                raise(1u << 16);
                return;
            }
            if ((word & 3) == 1) {                      // the controller keeps bits 127 to 8
                for (unsigned i = 0; i < 4; ++i) {
                    const uint32_t low = reply[3 - i], high = i < 3 ? reply[2 - i] : 0;
                    put(0x10 + 4 * i, low >> 8 | high << 24);
                }
            } else {
                put(0x10, reply[0]);
            }
            raise(1);
            if (word & 32) {
                if (!data) die("CMD%u: the driver expects data, the card has none", index);
                startData(get(0xc) & 1);
            } else if ((word & 3) == 3) {
                const uint64_t wait = card->busyUntil > now ? card->busyUntil - now : 0;
                const uint64_t block = ++dataTicket;
                move = Move();
                dataBusy = true;
                later(wait + 1, [this, block] {
                    if (block != dataTicket) return;
                    dataBusy = false;
                    if (!gone()) raise(2);
                });
            }
        });
    }

    uint32_t state()
    {
        uint32_t v = (commandBusy ? 1 : 0) | (dataBusy ? 2 : 0) | 0xf << 20 | 1u << 24;
        if (!gone() && card->busyUntil > now) v &= ~(1u << 20);
        if (!gone() && card->low && !card->lowReady) {  // between CMD11 and the end of the change
            v &= ~(0xfu << 20);
            if (signalRail.millivolts == 1800 && signalRail.on && (hc[0x3e] & 8) && sdClock() && !card->kind.switchFails) {
                card->lowReady = true;
                v |= 0xf << 20;
            }
        }
        return v;
    }

    uint32_t read(uint32_t at, unsigned width)
    {
        if (at == 0x24) return state();
        if (at == 0x20) {
            if (width != 4 || !move.open || move.write) die("port read");
            uint32_t v;
            memcpy(&v, &move.buffer[move.word], 4);
            move.word += 4;
            if (move.word == move.bytes) {
                move.open = false;
                if (move.block == move.blocks) endData();
                else step();
            }
            return v;
        }
        if (at == 0x208) return (get(0x200) & (1u << 16 | 1u << 29 | 1u << 30)) == 1u << 16 ? 128 : 0;
        uint32_t v = 0;
        memcpy(&v, hc + at, width);
        return v;
    }
    void write(uint32_t at, unsigned width, uint32_t v)
    {
        const uint32_t before = get(at & ~3u);
        switch (at) {
        case 0x20:
            if (width != 4 || !move.open || !move.write) die("port write");
            memcpy(&move.buffer[move.word], &v, 4);
            move.word += 4;
            if (move.word == move.bytes) {
                move.open = false;
                step();
            }
            return;
        case 0x30:
            put(0x30, get(0x30) & ~v);
            if (!(get(0x30) >> 16)) put(0x30, get(0x30) & ~(1u << 15));
            return;
        case 0x29:
            if ((v & 1) != (hc[0x29] & 1u)) askPower(v & 1 ? 2 : 1);
            hc[0x29] = uint8_t(v);
            return;
        case 0x2c:
            if (width != 2) die("clock control");
            hc[0x2c] = uint8_t(v | (v & 1 ? 2 : 0));
            hc[0x2d] = uint8_t(v >> 8);
            if (v >> 8) die("a divider");
            return;
        case 0x2f:
            if (v & 1) {
                const bool power = hc[0x29] & 1;
                const uint32_t status = get(0x240), caps = get(0x40);
                memset(hc, 0, 0x100);
                put(0x40, caps);
                hc[0xfe] = 2;
                stopData();
                commandBusy = false;
                if (power) {
                    put(0x240, status);
                    askPower(1);
                }
            }
            if (v & 2) {
                commandBusy = false;
                ++commandTicket;
            }
            if (v & 4) stopData();
            return;
        case 0x3e:
            if (width != 2) die("control 2");
            if ((v ^ hc[0x3e]) & 8) {
                if (sdClock()) die("the voltage changes while the clock runs");
                askPower(v & 8 ? 4 : 8);
            }
            hc[0x3e] = uint8_t(v);
            hc[0x3f] = uint8_t(v >> 8);
            return;
        case 0x248:
            put(0x240, get(0x240) & ~v);
            return;
        case 0x24c:
            if (get(0x240)) die("an answer before the question is taken");
            if (v & 2 || v & 8) return;
            answered = true;
            return;
        case 0x0e:
            command(uint16_t(v));
            return;
        case 0x200:
            put(at, v);
            return;
        default:
            break;
        }
        (void)before;
        memcpy(hc + at, &v, width);
    }

    // ---- all together
    void boot()
    {
        for (uint32_t i = 256; i < 1024; ++i) order.push_back(i);
        std::shuffle(order.begin(), order.end(), random);
        makeDatabase();
        makeSmmu();
        coreReset();
        cardRail.millivolts = signalRail.millivolts = 2960;
        rsc[0] = 0x00030001;
        rsc[(0xd00 + 0x28) / 4] = 1;                    // slot 0 is idle
        put(0x29, 0);
    }

    uint32_t load(uint64_t pa, unsigned width)
    {
        ++accesses;
        advance(0);
        if (pa >= 0x08804000 && pa < 0x08805000) {
            if (!clocked()) die("controller register %03llx is read without a clock", static_cast<unsigned long long>(pa & 0xfff));
            return read(uint32_t(pa & 0xfff), width);
        }
        if (width != 4) die("%u bytes at %llx", width, static_cast<unsigned long long>(pa));
        if (pa == 0x109000) return gcc[0x152020] & 1u << 9 ? 1u << 31 : 0;
        if (gcc.count(uint32_t(pa)) || (pa >= 0x114000 && pa < 0x114040)) return gcc[uint32_t(pa)];
        if (pa == 0x0f137000) return detectPin;
        if (pa == 0x0f137004) return card && !dead && (detectPin & 3) == 3 ? 1 : 0;
        if (pa == 0x0f1dd000) return pads;
        if (pa >= 0x18920000 && pa < 0x18930000) return slotTaken && pa == 0x18920d28 ? 0 : rsc[(pa - 0x18920000) / 4];
        if (pa >= 0x81c60000 && pa < 0x81c80000) {
            uint32_t v;
            memcpy(&v, &database[pa - 0x81c60000], 4);
            return v;
        }
        if (pa >= 0x15000000 && pa < 0x15100000) return smmu[(pa - 0x15000000) / 4];
        die("read of %llx", static_cast<unsigned long long>(pa));
    }

    void store(uint64_t pa, unsigned width, uint32_t v)
    {
        ++accesses;
        advance(0);
        if (pa >= 0x08804000 && pa < 0x08805000) {
            if (!clocked()) die("controller register %03llx is written without a clock", static_cast<unsigned long long>(pa & 0xfff));
            write(uint32_t(pa & 0xfff), width, v);
            return;
        }
        if (width != 4) die("%u bytes at %llx", width, static_cast<unsigned long long>(pa));
        switch (pa) {
        case 0x114000:
            gcc[0x114000] = v;
            if (v & 1) coreReset();
            return;
        case 0x114004: case 0x114014:
            gcc[uint32_t(pa)] = (v & 0x7fffffff) | (v & 1 && !clockDead ? 0 : 1u << 31);
            return;
        case 0x11401c: {
            if (hc[0x2c] & 4) die("the source changes while the card's clock runs");
            const uint32_t from = gcc[0x114020] >> 8 & 7;
            const uint32_t vote = from == 6 ? 1 : from == 2 ? 1u << 9 : 0;
            if (sourceStuck || (vote && !(gcc[0x152020] & vote))) {
                gcc[0x11401c] = v;
                return;
            }
            gcc[0x11401c] = v & ~1u;
            if (v & 1) source();
            return;
        }
        case 0x114020: case 0x114024: case 0x114028: case 0x11402c: gcc[uint32_t(pa)] = v; return;
        case 0x152020:
            if ((v & gcc[0x152020]) != gcc[0x152020]) die("somebody else's PLL vote is taken away");
            gcc[0x152020] = v;
            return;
        case 0x0f137000: detectPin = v; return;
        case 0x0f1dd000: pads = v; return;
        default: break;
        }
        if (pa >= 0x18920d00 && pa < 0x18930000) {
            const uint32_t at = uint32_t(pa - 0x18920000), in = at - 0xd00;
            rsc[at / 4] = v;
            if (sm8750_rpmh_drv2_owner != 0x53444330) die("the request slot is used while it belongs to %08x", sm8750_rpmh_drv2_owner);
            if (in >= 672 && in != 0x04 && in != 0x08) die("request slot %u is somebody else's", in / 672);
            if (in == 0x24 && v >> 24 & 1) {            // go
                rsc[(0xd00 + 0x28) / 4] = 0;
                for (unsigned c = 0; c < 4; ++c) rsc[(0xd00 + 0x40 + 24 * c) / 4] = 0;
                if (firmwareSilent) return;
                later(30, [this] {
                    for (unsigned c = 0; c < 4; ++c) {
                        if (!(rsc[(0xd00 + 0x2c) / 4] >> c & 1)) continue;
                        request(rsc[(0xd00 + 0x38 + 24 * c) / 4], rsc[(0xd00 + 0x3c + 24 * c) / 4]);
                        rsc[(0xd00 + 0x40 + 24 * c) / 4] = 1u << 8 | 1u << 16;
                    }
                    rsc[(0xd00 + 0x28) / 4] = 1;
                });
            }
            return;
        }
        if (pa >= 0x15000000 && pa < 0x15100000) {
            const uint32_t at = uint32_t(pa - 0x15000000);
            ++smmuWrites;
            if (at < 0x800 || (at >= 0x1000 && at < 0x80000 && !(at >= 0x1000 && at < 0x2000))) die("SMMU register %x", at);
            if (at < 0x2000 && smmuRefuses) return;
            if (at >= 0x800 && at < 0xc00 && smmu[at / 4] >> 31 && (smmu[at / 4] & 0x7fff) != 0x540) die("somebody else's stream");
            if (at >= 0x80000 && ((at - 0x80000) / 0x1000) < 8) die("somebody else's bank");
            if (at >= 0x80000 && (at & 0xfff) == 0x58) {
                smmu[at / 4] &= ~v;
                return;
            }
            smmu[at / 4] = v;
            return;
        }
        die("write of %llx", static_cast<unsigned long long>(pa));
    }
};

inline Machine *machine;

uintptr_t sd_map(uint64_t pa, uint32_t) {return uintptr_t(pa) | uintptr_t(1) << 44;}
inline uint64_t pa_of(uintptr_t at) {return at & ~(uintptr_t(1) << 44);}
uint32_t ld32(uintptr_t at) {return machine->load(pa_of(at), 4);}
uint16_t ld16(uintptr_t at) {return uint16_t(machine->load(pa_of(at), 2));}
uint8_t ld8(uintptr_t at) {return uint8_t(machine->load(pa_of(at), 1));}
void st32(uintptr_t at, uint32_t value) {machine->store(pa_of(at), 4, value);}
void st16(uintptr_t at, uint16_t value) {machine->store(pa_of(at), 2, value);}
void st8(uintptr_t at, uint8_t value) {machine->store(pa_of(at), 1, value);}
void sd_pause(uint32_t us) {machine->advance(us);}
uint64_t sd_now(void) {return machine->now;}
void sd_care(const void *, size_t) {}

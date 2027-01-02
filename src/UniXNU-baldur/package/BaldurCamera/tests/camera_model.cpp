// SPDX-License-Identifier: BSD-2-Clause-Patent
// The driver against a model of the hardware: a PMIC with supplies and pins, the power manager's request slot, two sensors and a lens motor on
// wires, a clock controller, the way to memory through the SMMU's tables. A register of a block without power, clock or bus vote stops the test,
// as it would stop the tablet; so does a write to a frame buffer that the program holds.
#define BALDUR_CAMERA_MODEL 1
#include "../BaldurCameraEngine.h"
#include <functional>
#include <map>
#include <stdarg.h>
#include <string>
#include <vector>

static bool verbose;
static std::string logged;
static void check(bool ok, int line, const char *what)
{
    if (ok) return;
    fprintf(stderr, "%s\nline %d: %s\n", logged.size() > 6000 ? logged.c_str() + logged.size() - 6000 : logged.c_str(), line, what);
    exit(1);
}
#define CHECK(x) check(bool(x), __LINE__, #x)

void camera_log(const char *format, ...)
{
    char text[500];
    va_list a;
    va_start(a, format);
    const int n = vsnprintf(text, sizeof text, format, a);
    va_end(a);
    CHECK(n < 230);                                                 // IOLog cuts long lines
    logged += std::string(text) + "\n";
    if (verbose) printf("Camera: %s\n", text);
}
void camera_flush(void) {}

extern "C" {volatile uint32_t sm8750_rpmh_drv2_owner, sm8750_mm_votes_owner, sm8750_mm_votes[SM8750_MM_WORDS];}

// ---- the model ------------------------------------------------------------------------------------------------------------------------
struct Rail {uint16_t peripheral, mv; bool on; uint8_t mode; bool dead = false; int wrong = 0;};

struct Wires {                                                      // one I2C bus: what the devices on it see
    uint32_t scl, sda;
    std::map<uint8_t, std::function<int(int phase, int byte)>> device;     // phase 0 address, 1 write (returns ack), 2 read (returns byte), 3 stop
    bool lastScl = true, lastSda = true, busy = false, ack = false, reading = false, pull = false, addressed = false;
    int bits = 0;
    uint8_t shift = 0, target = 0, out = 0;
};

struct SensorModel {
    std::map<uint16_t, uint8_t> r;
    uint16_t at = 0;
    int phase = 0;
    bool streams = false, silent = false, noStart = false;
    uint16_t id = 0;
    uint64_t since = 0;
    int refuseAt = -1, writes = 0;
};

struct Model {
    uint64_t us = 0, ns = 0;
    std::map<uint64_t, uint32_t> r;                                 // plain registers
    std::map<std::string, Rail> rails;
    std::map<uint32_t, std::string> railAt;                         // RPMh address -> name
    std::map<uint32_t, uint8_t> spmi;                               // peripheral << 8 | register
    std::vector<uint8_t> cmdDb;
    uint32_t mclk = 0, mxc = 0, mmcx = 0, mm1 = 0, mm0 = 0, sh1 = 0, votes = 0;
    std::vector<uint16_t> peripherals;
    Wires wire[2];
    SensorModel sensor[2];
    uint16_t lens = 0;
    uint8_t lensRegister[8] = {};
    bool lensDead = false, slotStuck = false, pllDead = false, tfeDead = false, smmuRefuses = false, noFrames = false, resetDead = false, foreignTitan = false, titanStuck = false;
    bool packed = false;                                            // lines without padding
    int dropDone = 0;                                               // merge that many "stored" messages into the next
    int cut = 0;                                                    // that many frames end early
    double light = 1;
    // write master
    std::vector<uint32_t> fifo;
    uint32_t writing = 0, stored = 0, reads = 0, writes = 0, dropped = 0;
    // The PMIC arbiter has one engine for all channels: a command takes 3 us, the next one meanwhile is dropped, and the answer stands in every channel. Now and
    // then one is refused although nobody else is there. Whoever comes to a channel without PmicBus.h's lock meets the other drivers.
    struct Command {uint64_t block = 0, until = 0; uint32_t command = 0;} underWay;
    uint32_t pmicAnswer = 0;
    bool inFrame = false;
    uint64_t frameStart = 0, frameNumber = 0;
    std::vector<uint8_t> memory;                                    // frames
    std::vector<uint64_t> tables;
    std::function<void(uint32_t)> onStore;                          // slot that is about to be overwritten

    static constexpr uint64_t kFramesPa = 0x9'4000'0000, kTablesPa = 0x8'8000'0000;

    void rail(const char *name, uint16_t peripheral, uint16_t mv, bool on, uint8_t mode = 7)
    {
        rails[name] = {peripheral, mv, on, mode};
        peripherals.push_back(peripheral);
    }
    Model()
    {
        rail("L1D_E0", 0x3c1, 1200, true);
        rail("L3D_E0", 0x3c3, 880, true, 4);                        // as Android leaves it: on, saving
        rail("L3I_E0", 0x8c3, 880, false);
        rail("L10B_E0", 0x1ca, 1800, false);
        rail("L18B_E0", 0x1d2, 1200, false);
        rail("L16B_E0", 0x1d0, 2904, false);
        rail("L11B_E0", 0x1cb, 1064, true);
        rail("L7B_E0", 0x1c7, 1800, false);
        rail("L6B_E0", 0x1c6, 1800, false);
        for (uint16_t pin : {0x893, 0x892, 0x0bf, 0x0b8}) {
            peripherals.push_back(pin);
            for (auto [reg, value] : std::map<uint8_t, uint8_t>{{4, 0x10}, {5, 0x10}, {0x40, 0}, {0x41, 0}, {0x42, 5}, {0x44, 0}, {0x45, 1}, {0x46, 0x80}})
                spmi[uint32_t(pin) << 8 | reg] = value;
        }
        // the resource database: one slave each for supplies, clocks, levels and buses would only add more of the same
        struct Entry {const char *name; uint32_t address; bool levels;};
        std::vector<Entry> entries;
        uint32_t address = 0x43000;
        for (auto &[name, _] : rails) {
            entries.push_back({name.c_str(), address, false});
            railAt[address] = name;
            address += 0x100;
        }
        entries.push_back({"C11A_E0", 0x44000, false});
        entries.push_back({"mxc.lvl", 0x30010, true});
        entries.push_back({"mmcx.lvl", 0x30020, true});
        entries.push_back({"MM1", 0x50010, false});
        entries.push_back({"MM0", 0x50020, false});
        entries.push_back({"SH1", 0x50030, false});
        cmdDb.resize(0x20000);
        auto put16 = [&](size_t at, uint32_t v) {cmdDb[at] = uint8_t(v), cmdDb[at + 1] = uint8_t(v >> 8);};
        auto put32 = [&](size_t at, uint32_t v) {put16(at, v & 0xffff), put16(at + 2, v >> 16);};
        put32(4, QCOM_CMD_DB_MAGIC);
        put16(8, 4);
        put16(10, 0);
        put16(12, uint32_t(24 * entries.size()));
        put16(14, uint32_t(entries.size()));
        size_t data = 0;
        for (size_t i = 0; i < entries.size(); ++i) {
            const size_t at = 144 + 24 * i;
            memcpy(&cmdDb[at], entries[i].name, strlen(entries[i].name));
            put32(at + 16, entries[i].address);
            put16(at + 20, entries[i].levels ? 20 : 0);
            put16(at + 22, uint32_t(data));
            if (!entries[i].levels) continue;
            for (uint32_t level : {0, 16, 48, 64, 128, 192, 256, 320, 384, 416}) {
                put16(144 + 24 * entries.size() + data, level);
                data += 2;
            }
        }
        wire[0].scl = 116, wire[0].sda = 115, wire[1].scl = 110, wire[1].sda = 109;
        for (int pin : {116, 115, 110, 109}) r[kTlmmPa + 0x1000 * pin] = 0x1 | 1 << 11;       // pulled down, not a GPIO of ours yet
        sensor[0].id = 0x08a8, sensor[1].id = 0x38ee;
        for (int i = 0; i < 2; ++i) wire[i].device[i ? 0x56 : 0x31] = [this, i](int phase, int byte) {return talk(i, phase, byte);};
        wire[1].device[0x0c] = [this](int phase, int byte) {return lensTalk(phase, byte);};
        r[kGccPa + kGccHfAxi] = 0x80000000;
        r[kCamccPa + kTitanTop] = 0x0022f801, r[kCamccPa + kTfe0] = 0x0022f801;
        for (const Branch &b : kBranches) if (b.at) r[kCamccPa + b.at] = 1u << 31;
        for (uint32_t at : {0x20060, 0x2005c, 0x20080, 0x2007c}) r[kCamccPa + at] = 1u << 31;
        r[kSmmuPa + 0x20] = 32;                                     // entries
        r[kSmmuPa + 0x24] = 1u << 31 | 5u << 28 | 24;               // 64 KiB pages, 64 global pages: more than the window. See ld()
        r[kSmmuPa + 0x24] = 3u << 28 | 24;                          // 4 KiB pages, 16 global ones, 24 banks
        r[kSmmuPa + 0x800] = 0x80000800, r[kSmmuPa + 0xc00] = 0x00000001;
        memory.assign(kFrameBytes, 0);
        tables.assign(kTableBytes / 8, 0);
        found = r;
        foundSpmi = spmi;
    }
    std::map<uint64_t, uint32_t> found;
    std::map<uint32_t, uint8_t> foundSpmi;

    // ---- power ----
    bool railOn(const char *n) {const Rail &x = rails[n]; return x.on && !x.dead;}
    bool pinHigh(uint16_t pin) {return (spmi[pin << 8 | 0x40] & 3) == 1 && (spmi[pin << 8 | 0x44] & 0x80) && (spmi[pin << 8 | 0x46] & 0x80);}
    bool pinClock(uint16_t pin) {return mclk && (spmi[pin << 8 | 0x40] & 3) == 1 && (spmi[pin << 8 | 0x44] & 0xf) == 3 && (spmi[pin << 8 | 0x46] & 0x80);}
    bool alive(int i)
    {
        return i ? railOn("L10B_E0") && railOn("L11B_E0") && railOn("L7B_E0") && pinHigh(0x892) && pinClock(0x0b8)
                 : railOn("L10B_E0") && railOn("L18B_E0") && railOn("L16B_E0") && pinHigh(0x893) && pinClock(0x0bf);
    }
    void sensorsLive()
    {
        for (int i = 0; i < 2; ++i) if (!alive(i)) sensor[i].streams = false, sensor[i].r.clear(), sensor[i].writes = 0;
        if (!railOn("L6B_E0")) lens = 0, memset(lensRegister, 0, sizeof lensRegister);
    }

    // ---- sensors ----
    int talk(int i, int phase, int byte)
    {
        SensorModel &s = sensor[i];
        if (!alive(i) || s.silent) return phase == 2 ? 0xff : 0;
        if (phase == 0) {
            if (!byte) s.phase = 0;
            return 1;
        }
        if (phase == 1) {
            if (s.phase < 2) {
                s.at = uint16_t(s.phase ? s.at | byte : byte << 8);
                ++s.phase;
                if (s.phase == 2 && s.writes++ == s.refuseAt) return 0;
                return 1;
            }
            s.r[s.at] = uint8_t(byte);
            if (s.at == 0x0100) {
                const bool on = byte & 1;
                if (on && !s.streams && !s.noStart) s.since = us, s.streams = true, frameStart = us + 5000, inFrame = false;
                if (!on) s.streams = false;
            }
            ++s.at;
            return 1;
        }
        if (phase == 2) {
            const uint16_t at = s.at++;
            const uint16_t idAt = i ? 0x0000 : 0x03f0;
            if (at == idAt) return s.id >> 8;
            if (at == idAt + 1) return s.id & 255;
            if (i && at == 5) return s.streams ? 7 : 0xff;
            return s.r[at];
        }
        return 0;
    }
    int lensPhase = 0, lensAt = 0;
    int lensTalk(int phase, int byte)
    {
        if (lensDead || !railOn("L6B_E0") || !railOn("L10B_E0")) return 0;
        if (phase == 0) lensPhase = 0;
        if (phase == 1) {
            if (!lensPhase++) lensAt = byte;
            else {
                lensRegister[lensAt & 7] = uint8_t(byte);
                if (lensAt == 4) {
                    const int to = (lensRegister[3] & 3) << 8 | byte;
                    CHECK(lensRegister[2] == 2);
                    lens = uint16_t(to);
                }
                ++lensAt;
            }
        }
        return 1;
    }

    // ---- wires ----
    bool drives(uint32_t pin)
    {
        const uint32_t v = r[kTlmmPa + 0x1000 * pin];
        return (v & 1 << 9) && !(v >> 2 & 0xf) && (!(v & 1 << 11) || (v & 1 << 12));
    }
    bool level(uint32_t pin)
    {
        const uint32_t v = r[kTlmmPa + 0x1000 * pin];
        if (drives(pin)) return r[kTlmmPa + 0x1000 * pin + 4] & 2;
        for (Wires &w : wire) if (pin == w.sda && w.pull) return false;
        return (v & 3) == 3;
    }
    void wires()
    {
        for (Wires &w : wire) {
            const bool scl = level(w.scl);
            bool sda = level(w.sda);
            if (w.lastScl && scl && w.lastSda && !sda && !w.pull) {     // start
                w.busy = true, w.bits = 0, w.addressed = false, w.reading = false, w.ack = false;
            } else if (w.lastScl && scl && !w.lastSda && sda) {         // stop
                w.busy = false;
                w.pull = false;
            } else if (w.busy && !w.lastScl && scl) {                   // sample
                if (w.bits < 8) {
                    if (!w.reading) w.shift = uint8_t(w.shift << 1 | sda);
                    ++w.bits;
                } else {
                    if (w.reading && sda) w.reading = false;            // the master wants no more
                    w.bits = 9;
                }
            } else if (w.busy && w.lastScl && !scl) {                   // change
                w.pull = false;
                if (w.bits == 8 && !w.reading) {
                    auto &d = w.device;
                    if (!w.addressed) {
                        w.target = w.shift >> 1;
                        w.addressed = d.count(w.target) && d[w.target](0, w.shift & 1);
                        w.pull = w.addressed;
                        if (!w.addressed) w.busy = false;
                    } else w.pull = d[w.target](1, w.shift);
                    w.ack = w.pull;
                } else if (w.bits == 9 || (w.reading && w.bits < 8)) {
                    if (w.bits == 9) {
                        w.bits = 0;
                        if (w.addressed && (w.shift & 1) && !w.reading && w.ack && !w.device.empty() && first) w.reading = true;
                        if (w.reading) w.out = uint8_t(w.device[w.target](2, 0));
                    }
                    if (w.reading) w.pull = !(w.out >> (7 - w.bits) & 1);
                }
                first = w.busy && w.bits == 8 && w.addressed && !w.reading && w.shift == uint8_t(w.target << 1 | 1);
            }
            sda = level(w.sda);
            w.lastScl = scl, w.lastSda = sda;
        }
    }
    bool first = false;

    // ---- registers ----
    uint32_t &cc(uint32_t at) {return r[kCamccPa + at];}
    bool titan() {return !(cc(kTitanTop) & 1) || titanStuck;}
    bool tfe() {return titan() && !(cc(kTfe0) & 1);}
    bool pll(uint32_t at) {return titan() && !pllDead && (cc(at) & 5) == 5 && (cc(at + 4) & 1);}
    bool branch(uint32_t at) {return cc(at) & 1;}
    bool camera() {return tfe() && pll(0) && pll(0x3000) && branch(0x212bc) && branch(0x21030) && branch(0x2137c) && branch(0x2136c) && (mm1 & 1u << 29);}
    bool phyClock(int i) {return titan() && pll(0) && branch(i ? 0x20080 : 0x20060) && branch(i ? 0x2007c : 0x2005c) && (cc(i ? 0x20068 : 0x20048) == 0x301);}
    bool phyOn(int i)
    {
        const uint64_t phy = i ? 0x9529000 : 0x9527000;
        const Rail &core = rails[i ? "L3I_E0" : "L3D_E0"];
        return phyClock(i) && r[phy + 0x1014] == 0xd5 && !(r[phy + 0x1000] & 1) && r[phy + 0x1018] == 1 && r[phy + 8] == (i ? 29u : 31u) && r[phy + 0xe08] == (i ? 29u : 31u) &&
               core.on && (core.mode & 7) == 7;
    }

    static bool in(uint64_t at, uint64_t base, uint64_t bytes) {return at >= base && at < base + bytes;}
    void mayTouch(uint64_t at)
    {
        if (in(at, kCsidPa, 0x6000) || in(at, kVfePa, 0x4000)) CHECK(camera());
        if (in(at, 0x9527000, 0x2000)) CHECK(phyClock(0));
        if (in(at, 0x9529000, 0x2000)) CHECK(phyClock(1));
        if (in(at, kCamccPa, 0x30000)) CHECK(!(r[kGccPa + kGccAhb] >> 31));
    }

    int channelOf(uint32_t index) {return index < peripherals.size() ? peripherals[index] : -1;}
    uint8_t pmicRead(uint32_t peripheral, uint8_t reg)
    {
        for (auto &[name, x] : rails) {
            if (x.peripheral != peripheral) continue;
            const uint16_t mv = uint16_t(x.mv + x.wrong);
            switch (reg) {
            case 0x04: return 0x04;
            case 0x08: return x.on && !x.dead ? 0x80 : 0;
            case 0x40: return uint8_t(mv);
            case 0x41: return uint8_t(mv >> 8);
            case 0x45: return x.mode;
            case 0x46: return x.on && !x.dead ? 0x80 : 0;
            }
            return 0;
        }
        return spmi[peripheral << 8 | reg];
    }

    void arbiter()                                                  // what has come through by now
    {
        if (!underWay.block || us < underWay.until) return;
        const uint64_t block = underWay.block;
        const uint8_t reg = uint8_t(underWay.command >> 4);
        if (in(block, 0x0c900000, 0x400000)) {
            spmi[uint32_t(channelOf(uint32_t(block - 0x0c900000) / 0x200)) << 8 | reg] = uint8_t(r[block + 0x10]);
            sensorsLive();
        } else {
            pmicAnswer = pmicRead(uint32_t(channelOf(uint32_t(block - 0x0c4c0000) / 0x20)), reg);
        }
        r[block + 8] = 1;
        underWay.block = 0;
    }
    void pmicCommand(uint64_t block, uint32_t command, bool refuse)
    {
        CHECK(!underWay.block);
        r[block + 8] = refuse ? 1 | 1u << 3 : 0;
        if (refuse) ++dropped;
        else underWay = {block, us + 3, command};
    }

    uint32_t load(uint64_t at)
    {
        mayTouch(at);
        arbiter();
        if (in(at, 0x0c4c0000, 0x40000) || in(at, 0x0c900000, 0x400000)) {
            CHECK(baldur_pmic_busy);
            if ((at & 0x1f) == 0x18) return pmicAnswer;
        }
        if (at == 0x0c400000) return 0x80010000;
        if (at == 0x0c400004) return uint32_t(peripherals.size());
        if (in(at, 0x0c403000, 0x8000)) {const int p = channelOf(uint32_t(at - 0x0c403000) / 4); return p < 0 ? 0 : uint32_t(p) | 0x80000000u;}
        if (in(at, 0x0c42a000, 0x8000)) return 0;
        if (in(at, 0x81c60000, 0x20000)) {uint32_t v; memcpy(&v, &cmdDb[at - 0x81c60000], 4); return v;}
        if (at == 0x18920000) return 0x00030000;
        if (at == 0x18920000 + 0xd00 + 0x28) return slotStuck ? 0 : 1;
        if (in(at, kTlmmPa, 0x100000) && (at & 0xfff) == 4) return (r[at] & ~1u) | level(uint32_t(at - kTlmmPa) >> 12);
        if (in(at, kCamccPa, 0x30000)) {
            const uint32_t reg = uint32_t(at - kCamccPa);
            if (reg == 0 || reg == 0x3000) return (r[at] & 0x7fffffff) | uint32_t(titan() && !pllDead && (r[at] & 4) && (cc(reg + 4) & 1)) << 31;
            if (reg == kTitanTop || reg == kTfe0) return (r[at] & 0x7fffffff) | uint32_t(reg == kTitanTop ? titan() || foreignTitan : tfe()) << 31;
            if (reg == kTitanTop + 4) return titan() ? 1u << 16 : 1u << 15;
            if (reg == kTfe0 + 4) return tfe() && !tfeDead ? 1u << 16 : 1u << 15;
            for (const Branch &b : kBranches) if (b.at == reg) return off(reg);
            if (reg == 0x20060 || reg == 0x2005c || reg == 0x20080 || reg == 0x2007c) return off(reg);
        }
        if (at == kCsidPa || at == kVfePa) return 0x80000001;
        if (at == kCsidPa + 0x180) return r[at] | (r[kCsidPa + 0x1a0] ? 4 : 0);
        return r[at];
    }
    uint32_t off(uint32_t reg)
    {
        const bool runs = branch(reg) && titan() && pll(0) && reg != 0x210bc && reg != 0x21120;      // the other two TFEs have no power
        return (cc(reg) & 0x7fffffff) | uint32_t(!runs) << 31;
    }

    void vote(uint32_t address, uint32_t value)
    {
        ++votes;
        if (address == 0x44004) mclk = value;
        else if (address == 0x30010) mxc = value;
        else if (address == 0x30020) mmcx = value;
        else if (address == 0x50010) {
            mm1 = value;
            if (!(value & 1u << 29)) CHECK(!titan());               // the bus goes away under the camera
        } else if (address == 0x50020) mm0 = value;
        else if (address == 0x50030) sh1 = value;
        else {
            CHECK(railAt.count(address & ~0xffu));
            Rail &x = rails[railAt[address & ~0xffu]];
            switch (address & 0xff) {
            case 0: x.mv = uint16_t(value); break;
            case 4:
                if (!value) CHECK(railAt[address & ~0xffu] != "L1D_E0" && railAt[address & ~0xffu] != "L3D_E0" && railAt[address & ~0xffu] != "L11B_E0");
                x.on = value;
                break;
            case 8: x.mode = uint8_t(value); break;
            default: CHECK(false);
            }
        }
        sensorsLive();
    }

    void store(uint64_t at, uint32_t v)
    {
        mayTouch(at);
        if (in(at, 0x0c4c0000, 0x40000)) {
            const uint64_t block = at & ~0x1full;
            CHECK(at == block && (v >> 27) == 1 && baldur_pmic_busy);
            arbiter();
            pmicCommand(block, v, !(++reads % 37));
            return;
        }
        if (in(at, 0x0c900000, 0x400000)) {
            const uint64_t block = at & ~0x1ffull;
            CHECK(baldur_pmic_busy);
            arbiter();
            r[at] = v;
            if (at != block) return;
            const uint32_t p = uint32_t(channelOf(uint32_t(block - 0x0c900000) / 0x200));
            CHECK(p == 0x893 || p == 0x892 || p == 0x0bf || p == 0x0b8);        // only pins, never a supply
            pmicCommand(block, v, !(++writes % 7));
            return;
        }
        r[at] = v;
        if (at == 0x18920000 + 0xd00 + 0x24 && (v & 1u << 24)) {
            const uint64_t slot = 0x18920000 + 0xd00;
            CHECK(r[slot + 0x2c] == 1);
            vote(r[slot + 0x38], r[slot + 0x3c]);
            r[slot + 0x34 + 12] = 1u << 8 | 1u << 16;
        }
        if (in(at, kTlmmPa, 0x100000)) wires();
        if (in(at, kCamccPa, 0x30000)) {
            const uint32_t reg = uint32_t(at - kCamccPa);
            for (uint32_t source : {0x21064, 0x212a4, 0x21018, 0x212cc, 0x20044, 0x20064}) if (reg == source) {
                CHECK(titan());
                r[at] &= 2u;                                        // the change is taken at once
            }
        }
        if (in(at, kSmmuPa, kSmmuBytes)) {
            const uint32_t reg = uint32_t(at - kSmmuPa);
            if (smmuRefuses && reg >= 0x800 && reg < 0x880) r[at] = found[at];
            if (reg >= 0x1000 * 16 && (reg & 0xfff) == 0x58) r[at] = 0;                 // fault status: cleared by writing
        }
        if (at == kCsidPa + 0x10c && v == 5) r[kCsidPa + 0x180] |= resetDead ? 0 : 1;
        for (auto [clear, status] : std::map<uint32_t, uint32_t>{{0x188, 0x180}, {0x1a8, 0x1a0}, {0x1b8, 0x1b0}, {0x22c, 0x224}})
            if (at == kCsidPa + clear) r[kCsidPa + status] &= ~v;
        if (at == kVfePa + 0x2c04) {
            CHECK(fifo.size() < 4);
            fifo.push_back(v << 8);
        }
        if (at == kVfePa + 0x2c00 && !(v & 1)) fifo.clear(), writing = 0;
    }

    // ---- frames ----
    uint8_t *translate(uint32_t iova)
    {
        for (uint32_t i = 0; i < 32; ++i) {
            const uint32_t smr = r[kSmmuPa + 0x800 + 4 * i], to = r[kSmmuPa + 0xc00 + 4 * i];
            if (smr != (0x80000000u | 0x1c00)) continue;
            const uint64_t bank = kSmmuPa + (16 + (to & 0xff)) * 0x1000;
            CHECK(r[bank] & 1);
            const uint64_t root = r[bank + 0x20] | uint64_t(r[bank + 0x24] & 0xffff) << 32;
            CHECK(root == kTablesPa);
            uint64_t table = root;
            for (int shift = 30; shift >= 12; shift -= 9) {
                const uint64_t entry = tables[(table - kTablesPa) / 8 + ((iova >> shift) & 511)];
                if ((entry & 3) != 3) return nullptr;
                table = entry & 0x0000fffffffff000ull;
                if (shift == 12) CHECK((entry >> 6 & 3) == 1 && (entry >> 10 & 1) && (entry >> 53 & 3) == 3);
            }
            CHECK(in(table, kFramesPa, kFrameBytes));
            return &memory[table - kFramesPa + (iova & 0xfff)];
        }
        return nullptr;
    }
    void frame(int i)
    {
        const Board &b = kCameras[i];
        SensorModel &s = sensor[i];
        const uint32_t line = packed ? packedLine(b.width) : paddedLine(b.width);
        const uint32_t exposure = i ? uint32_t(s.r[0x202]) << 8 | s.r[0x203] : uint32_t(s.r[0x202]) << 8 | s.r[0x203];
        const double gain = i ? (s.r[0x204] * 256 + s.r[0x205]) / 32.0 : (s.r[0x204] * 256 + s.r[0x205]) / 1024.0;
        const bool bars = i ? s.r[0x601] == 2 : s.r[0x8c] == 1 && s.r[0x8d] == 0x10;
        const double grey = 200 * light * exposure / 1000.0 * gain;
        // How sharp: a pattern of one pixel's period, strongest with the lens at 600.
        const double sharp = i ? 0.5 / (1 + (lens - 600.0) * (lens - 600.0) / 4000) : 0.1;
        if (onStore) onStore((writing - kWindow) / kSlotBytes);
        auto put = [&](uint32_t at, const uint8_t *p, uint32_t n) {
            while (n) {
                const uint32_t part = n < 0x1000 - (at & 0xfff) ? n : 0x1000 - (at & 0xfff);
                uint8_t *to = translate(writing + at);
                CHECK(to);
                memcpy(to, p, part);
                at += part, p += part, n -= part;
            }
        };
        std::vector<uint8_t> row(line);
        const uint32_t rows = cut ? b.height / 2 : b.height;
        if (cut) --cut;
        for (uint32_t y = 0; y < rows; ++y) {
            if (y % 16 > 1 && y + 6 < b.height) continue;           // lines nobody looks at
            for (uint32_t x = 0; x < b.width; x += 4) {
                uint8_t *p = &row[x / 4 * 5];
                p[4] = 0;
                for (uint32_t n = 0; n < 4; ++n) {
                    const uint32_t which = ((y & 1) << 1 | (n & 1));
                    static const uint8_t rggb[4] = {0, 1, 1, 2}, grbg[4] = {1, 0, 2, 1};
                    const uint8_t colour = (b.bayer == 0 ? rggb : grbg)[which];
                    double v;
                    if (bars) v = (0xf ^ (7 & (x * 8 / b.width))) >> colour & 1 ? 900 : 0;
                    else v = grey * (n & 2 ? 1 + sharp : 1 - sharp);
                    const uint32_t code = v + 64 > 1023 ? 1023 : uint32_t(v + 64);
                    p[n] = uint8_t(code >> 2);
                    p[4] |= uint8_t((code & 3) << (2 * n));
                }
            }
            put(y * line, row.data(), line);
        }
    }
    void step()                                                     // to now
    {
        for (int i = 0; i < 2; ++i) {
            const Board &b = kCameras[i];
            if (!sensor[i].streams || noFrames) continue;
            const uint64_t lineNs = 100000000000ull / (uint64_t(b.fps100) * b.frameLines), length = lineNs * b.frameLines / 1000, visible = lineNs * b.height / 1000;
            while (us >= frameStart + (inFrame ? visible : 0)) {
                const bool path = phyOn(i) && camera() && (r[kCsidPa + 0x880] >> 20 & 0xf) == uint32_t(i ? 4 : 3) && (r[kCsidPa + 0x5480] >> 31) && r[kCsidPa + 0x5488] == 1;
                if (!inFrame) {
                    CHECK(exposureFits(i));
                    if (path) r[kCsidPa + 0x224] |= 1u << 12;
                    writing = 0;
                    if (path && (r[kVfePa + 0x2c00] & 1) && !fifo.empty()) writing = fifo.front(), fifo.erase(fifo.begin());
                    inFrame = true;
                } else {
                    if (path) r[kCsidPa + 0x224] |= 1u << 9;
                    if (path && writing) {
                        frame(i);
                        ++frameNumber;
                        if (dropDone) --dropDone;
                        else r[kCsidPa + 0x1a0] |= 1u << 16;
                    }
                    inFrame = false;
                    frameStart += length;
                }
            }
        }
    }
    bool exposureFits(int i) {return uint32_t(sensor[i].r[0x202] << 8 | sensor[i].r[0x203]) + kCameras[i].exposureSpare <= kCameras[i].frameLines;}

    // ---- what must be true after stop() ----
    void cold(int line)
    {
        auto bad = [line](const char *what) {check(false, line, what);};
        if (mclk) bad("the clock still runs");
        for (const char *n : {"L10B_E0", "L18B_E0", "L16B_E0", "L7B_E0", "L6B_E0"}) if (rails[n].on) bad(n);
        if (!rails["L1D_E0"].on || !rails["L3D_E0"].on || !rails["L11B_E0"].on) bad("a supply of others is off");
        if (sensor[0].streams || sensor[1].streams) bad("a sensor streams");
        if (titan() || (cc(kTfe0) & 1) == 0) bad("a power switch is on");
        for (auto &[at, v] : found) {
            if (in(at, kCamccPa, 0x30000) || in(at, kTlmmPa, 0x100000) || in(at, kGccPa, 0x4000) || in(at, kSmmuPa, 0x1000))
                if (load(at) != v) {
                    fprintf(stderr, "%#llx: %08x, was %08x\n", at, load(at), v);
                    bad("a register is not as it was");
                }
        }
        for (auto &[at, v] : foundSpmi) if (spmi[at] != v) bad("a PMIC pin is not as it was");
        for (uint32_t bank = 0; bank < 24; ++bank) if (r[kSmmuPa + (16 + bank) * 0x1000] & 1) bad("a context of the SMMU is still on");
        for (size_t i = 0; i < memory.size(); i += 4093) if (memory[i]) bad("a picture is still in memory");
        if (sm8750_mm_votes_owner || sm8750_rpmh_drv2_owner) bad("a lock is still held");
        if (sm8750_mm_votes[sm8750_mm_need_index(SM8750_MM_MM1, SM8750_MM_CAMERA)]) bad("the bus is still wanted");
    }
};

static Model *m;
static int guarded;

struct Mapping {uint64_t pa; uint32_t bytes;};
static std::vector<Mapping> maps;
uintptr_t camera_map(uint64_t pa, uint32_t bytes)
{
    maps.push_back({pa, bytes});
    return uintptr_t(0x100000000ull * maps.size());                 // never touched as memory
}
static uint64_t physical(uintptr_t at)
{
    const Mapping &w = maps[(at >> 32) - 1];
    CHECK((at & 0xffffffff) < w.bytes && !(at & 3));
    return w.pa + (at & 0xffffffff);
}
uint32_t ld32(uintptr_t at)
{
    m->step();
    return m->load(physical(at));
}
void st32(uintptr_t at, uint32_t value)
{
    m->step();
    m->store(physical(at), value);
}
void camera_pause(uint32_t us)
{
    CHECK(!guarded);
    m->us += us;
    m->step();
}
void camera_spin(uint32_t ns)
{
    m->ns += ns;
    m->us += m->ns / 1000;
    m->ns %= 1000;
}
uint64_t camera_us(void) {return m->us;}
uint64_t camera_ticks(void) {return m->us * 24;}
void camera_fresh(const void *, size_t) {}
void *camera_buffer(size_t bytes) {return malloc(bytes);}
void camera_buffer_free(void *at, size_t) {free(at);}
void baldur_camera_guard(bool enter)
{
    guarded += enter ? 1 : -1;
    CHECK(guarded == 0 || guarded == 1);
}

// ---- tests ----------------------------------------------------------------------------------------------------------------------------
// Stand-ins: the real tables are not part of the source.
constexpr uint16_t kFrontCommon[][2] = {{0x031c, 0x60}, {0x0340, 0x09}, {0x0341, 0xf4}}, kFrontMode[][2] = {{0x0202, 0x09}, {0x0203, 0x04}};
constexpr uint16_t kRearReset[][2] = {{0x6028, 0x4000}, {0x6010, 0x0001}}, kRearInit[][2] = {{0x6226, 0x0001}}, kRearMode[][2] = {{0x0340, 0x0c70}, {0x0202, 0x0100}};
constexpr SensorTables kTables[2] = {{{{kFrontCommon, 3, 0}, {kFrontMode, 2, 0}, {nullptr, 0, 0}}}, {{{kRearReset, 2, 15}, {kRearInit, 1, 5}, {kRearMode, 2, 0}}}};

struct Bench {
    Model model;
    Engine engine;
    Memory memory;
    Options options = {0, 50, false, true, 90, 4};
    Bench()
    {
        m = &model;
        maps.clear();
        logged.clear();
        for (volatile uint32_t &w : sm8750_mm_votes) w = 0;
        sm8750_mm_votes_owner = 0;
        sm8750_rpmh_drv2_owner = 0;
        memory = {model.memory.data(), model.tables.data(), {nullptr, [](void *, uint32_t at) {return Model::kFramesPa + at;}},
                  {nullptr, [](void *, uint32_t at) {return Model::kTablesPa + at;}}};
        CHECK(engine.open());
    }
    bool start(unsigned camera, bool pattern = false) {return engine.start(camera, pattern, kTables[camera], memory, options);}
    // Returns frames that came.
    uint32_t run(uint32_t ms, const std::function<void()> &each = nullptr)
    {
        const uint64_t end = model.us + 1000ull * ms;
        const uint32_t before = engine.frames();
        while (model.us < end) {
            const Engine::Event e = engine.poll();
            if (e == Engine::Dead) break;
            if (e == Engine::Stored && each) each();
            camera_pause(engine.pauseUs());
        }
        return engine.frames() - before;
    }
    void end(int line)
    {
        engine.stop();
        CHECK(!engine.isOn());
        model.cold(line);
        engine.stop();                                              // twice is harmless
    }
};
static bool said(const char *what) {return logged.find(what) != std::string::npos;}

static void levelOne()
{
    Bench b;
    CHECK(b.engine.identify(0) && b.engine.identify(1));
    CHECK(said("register 03f0 says 08a8") && said("register 0000 says 38ee"));
    CHECK(!b.model.mm1 && b.model.titan() == false);
    b.model.cold(__LINE__);
    b.model.sensor[0].silent = true;
    b.model.sensor[1].id = 0x1234;
    CHECK(!b.engine.identify(0) && !b.engine.identify(1));
    CHECK(said("does not answer on its bus") && said("NOT THE EXPECTED SENSOR"));
    b.model.cold(__LINE__);
}

// Whatever the arbiter refuses, a camera starts and its pins go back to what they were.
static void arbiter()
{
    uint32_t dropped = 0;
    for (unsigned first = 0; first < 37; ++first) for (unsigned camera = 0; camera < 2; ++camera) {
        Bench b;
        b.model.reads = first;
        b.model.writes = first;
        CHECK(b.start(camera));
        CHECK(!said("cannot be read") && !said("does not take"));
        b.end(__LINE__);
        CHECK(!said("not back as it was"));
        dropped += b.model.dropped;
    }
    CHECK(dropped > 20);
}

static void bars()
{
    for (unsigned camera = 0; camera < 2; ++camera) {
        Bench b;
        CHECK(b.start(camera, true));
        const uint32_t n = b.run(1000);
        CHECK(n >= 28 && n <= 31 && !b.engine.lost());
        logged.clear();
        b.engine.logBars();
        // red, green, blue of bar n are the bits 0, 1, 2 of 7 - n in the model
        CHECK(said("bar 0: red 900 green 900 blue 900") && said("bar 7: red 0 green 0 blue 0") && said("bar 1: red 0 green 900 blue 900") &&
              said("bar 4: red 900 green 900 blue 0"));
        b.end(__LINE__);
        CHECK(b.start(camera, true));                               // and again
        CHECK(b.run(500) >= 13);
        b.end(__LINE__);
    }
}

// A program that holds each frame for a while: nobody writes into it, and it always gets the newest.
static void program()
{
    for (const bool packed : {false, true}) {
        Bench b;
        b.model.packed = packed;
        CHECK(b.start(1));
        int held = Ring::kNone;
        uint32_t got = 0, last = 0;
        uint64_t before = 0;
        b.model.onStore = [&](uint32_t slot) {CHECK(int(slot) != held && int(slot) != b.engine.ring.newest());};
        CHECK(b.run(2000, [&] {
            if (got % 3 == 1 && b.engine.frames() % 2) return;      // slow at times
            baldur_camera_guard(true);
            held = b.engine.ring.hold();
            const BaldurCameraFrame f = b.engine.about[held];
            baldur_camera_guard(false);
            CHECK(f.slot == uint32_t(held) && f.sequence == b.engine.frames() && f.sequence > last && f.width == 4080 && f.height == 3072);
            CHECK(f.stride == (packed ? 5100u : 5104u) && f.bytes == f.stride * 3072 && f.bytes + 16 <= kSlotBytes && f.bayer == 1 && f.turn == 2);
            CHECK(f.start > before && (!before || (f.start - before) % (33266 * 24) < 33266 * 24));
            last = f.sequence;
            before = f.start;
            ++got;
        }) >= 58);
        CHECK(got > 30 && !b.engine.lost());
        b.end(__LINE__);
    }
}

static void light()
{
    for (unsigned camera = 0; camera < 2; ++camera) {
        for (const double brightness : {0.02, 0.3, 1.0, 30.0}) {
            Bench b;
            b.model.light = brightness;
            CHECK(b.start(camera));
            CHECK(b.run(3000) > 80);
            const SensorModel &s = b.model.sensor[camera];
            const uint32_t lines = uint32_t(s.r.at(0x202)) << 8 | s.r.at(0x203), us = uint32_t(uint64_t(lines) * 100000000 / (kCameras[camera].fps100 * uint64_t(kCameras[camera].frameLines)));
            const uint32_t mean = b.engine.light().mean();
            const bool dark = brightness == 0.02 && camera == 0;
            if (verbose) printf("  %u: light %g: mean %u, %u us, gain %u\n", camera, brightness, mean, us, s.r.at(0x204) << 8 | s.r.at(0x205));
            if (dark ? mean > 170 : mean < 125 || mean > 180) check(false, __LINE__, (std::to_string(mean) + " at " + std::to_string(brightness)).c_str());
            if (us >= 9900) CHECK(us % 10000 < 20 || us % 10000 > 9980);        // whole half periods of 50 Hz
            b.end(__LINE__);
        }
    }
}

static void focus()
{
    Bench b;
    b.model.light = 0.5;
    CHECK(b.start(1));
    CHECK(b.run(4000) > 100);
    CHECK(b.model.lens >= 570 && b.model.lens <= 630);
    b.end(__LINE__);
    CHECK(b.model.lensRegister[2] == 0);
    b.model.lensDead = true;                                        // pictures come without it
    CHECK(b.start(1));
    CHECK(b.run(500) > 12 && said("fixed focus"));
    b.end(__LINE__);
}

// Merged messages, frames cut short, a sensor that stops: the stream goes on or ends, and nothing stays on.
static void trouble()
{
    Bench b;
    CHECK(b.start(0));
    b.run(300);
    b.model.dropDone = 1;
    b.run(400);
    b.model.cut = 2;
    CHECK(b.run(1000) > 24);
    CHECK(b.engine.lost() >= 2 && b.engine.lost() <= 5);
    b.model.fifo.clear();                                           // the write master forgets its addresses: one, then all
    CHECK(b.run(1000) > 27 && !said("no frame for"));
    b.model.fifo.clear();
    b.model.writing = 0;
    CHECK(b.run(2000) > 40 && said("no frame for 150 ms"));
    b.model.noFrames = true;
    const uint64_t still = b.model.us;
    b.run(5000);
    CHECK(b.model.us - still < 3300000);                            // given up after three seconds
    b.end(__LINE__);

    Bench c;
    c.model.sensor[0].noStart = true;
    CHECK(c.start(0));
    const uint64_t start = c.model.us;
    CHECK(c.run(10000) == 0 && c.model.us - start < 3200000 && said("no frame for 1500 ms"));
    c.end(__LINE__);
}

// Every way a start can fail, and every step it can be told to end after.
static void failures()
{
    const std::vector<std::pair<const char *, std::function<void(Model &)>>> ways = {
        {"does not answer on its bus", [](Model &x) {x.sensor[0].silent = x.sensor[1].silent = true;}},
        {"a supply is missing", [](Model &x) {x.rails["L10B_E0"].dead = true;}},
        {"NOT switched on", [](Model &x) {x.rails["L10B_E0"].wrong = 300;}},
        {"NOT GOOD", [](Model &x) {x.rails["L10B_E0"].wrong = -300;}},
        {"is not on at the PHY's voltage", [](Model &x) {x.rails["L1D_E0"].wrong = 200;}},
        {"does not lock", [](Model &x) {x.pllDead = true;}},
        {"DOES NOT COME ON", [](Model &x) {x.tfeDead = true;}},
        {"is not given to us", [](Model &x) {x.smmuRefuses = true;}},
        {"does not say that its reset is done", [](Model &x) {x.resetDead = true;}},
        {"is refused", [](Model &x) {x.sensor[0].refuseAt = x.sensor[1].refuseAt = 3;}},
    };
    for (unsigned camera = 0; camera < 2; ++camera) {
        for (auto &[what, how] : ways) {
            Bench b;
            how(b.model);
            const bool started = b.start(camera);
            if (started && std::string(what) == "is refused") {}    // the bus tries twice: one refusal is no failure
            else check(!started && said(what), __LINE__, what);
            b.model.rails["L1D_E0"].wrong = 0;
            b.end(__LINE__);
        }
        for (unsigned stop = 1; stop <= 12; ++stop) {
            Bench b;
            b.options.stop = stop;
            CHECK(!b.start(camera) && said("ends here"));
            b.end(__LINE__);
        }
        Bench b;                                                    // somebody else's camera domain is not touched
        b.model.foreignTitan = true;
        b.model.r[kGccPa + kGccHfAxi] = b.model.found[kGccPa + kGccHfAxi] = 1;     // whoever uses it has this clock on
        const uint32_t before = b.model.cc(kTitanTop);
        CHECK(!b.start(camera) && said("somebody else's") && b.model.cc(kTitanTop) == before);
        b.model.foreignTitan = false;
        b.engine.stop();
        CHECK(b.model.mm1 >> 29 & 1);                               // and keeps the bus it lives on
        for (volatile uint32_t &w : sm8750_mm_votes) w = 0;
        b.end(__LINE__);
        Bench s;                                                    // the power switch does not go off: the bus must not go away under it
        CHECK(s.start(camera) && s.run(200) > 2);
        s.model.titanStuck = true;
        s.engine.stop();
        CHECK(said("its clocks and the bus do too") && !s.engine.isOn() && !s.model.mclk && (s.model.r[kGccPa + kGccHfAxi] & 1) && (s.model.mm1 >> 29 & 1));
        CHECK(!s.start(camera) && said("somebody else's"));
        s.engine.stop();
        CHECK(!s.model.rails["L10B_E0"].on && (s.model.r[kGccPa + kGccHfAxi] & 1) && (s.model.mm1 >> 29 & 1));
        Bench c;                                                    // the stream's entry in the SMMU is taken
        c.model.r[kSmmuPa + 0x800 + 20] = 0x80001c00;
        c.model.found[kSmmuPa + 0x800 + 20] = 0x80001c00;
        CHECK(!c.start(camera) && said("belongs to entry 5 already"));
        c.end(__LINE__);
        Bench d;
        CHECK(!d.engine.start(camera, false, SensorTables{}, d.memory, d.options) && said("without its register tables"));
        d.end(__LINE__);
    }
    Bench b;                                                        // the request slot hangs: nothing is on, nothing was touched
    b.model.slotStuck = true;
    CHECK(!b.start(0) && said("the request slot is busy"));
    b.engine.stop();
    CHECK(!b.model.votes);
}

static void votes()
{
    Bench b;
    CHECK(b.start(0));
    CHECK(b.model.mm1 == (1u << 30 | 1u << 29 | 1) && b.model.mxc == 8 && b.model.mmcx == 8);          // level 384 is the ninth
    CHECK(b.model.rails["L3D_E0"].mode == 7);
    // A video coder comes and goes: the bus stays while the camera runs. Then the other way round.
    const uint32_t need[3] = {256, 256, SM8750_MM_BCM_ON}, none[3] = {0, 0, 0};
    struct Other {
        static uint32_t address(void *, unsigned i) {return i == 0 ? 0x30010 : i == 1 ? 0x30020 : 0x50010;}
        static int level(void *, unsigned, uint32_t v, uint32_t *index) {*index = v == 384 ? 8 : v == 256 ? 6 : 0; return 0;}
        static int send(void *, const Sm8750MmCmd *c, unsigned n) {for (unsigned i = 0; i < n; ++i) m->vote(c[i].addr, c[i].data); return 0;}
        static void sleep(void *, uint32_t) {}
    };
    const Sm8750MmVotesOps ops = {nullptr, Other::address, Other::level, Other::send, Other::sleep, nullptr};
    Sm8750MmVotes video = {};
    video.words = sm8750_mm_votes, video.lock = &sm8750_mm_votes_owner, video.tag = Sm8750MmTagVideo, video.client = SM8750_MM_VIDEO, video.ops = &ops;
    CHECK(!sm8750_mm_votes_update(&video, SM8750_MM_ALL, need));
    CHECK(!sm8750_mm_votes_update(&video, SM8750_MM_ALL, none));
    CHECK((b.model.mm1 & 1u << 29) && b.model.mmcx == 8);
    CHECK(b.run(300) > 5);
    CHECK(!sm8750_mm_votes_update(&video, SM8750_MM_ALL, need));
    b.end(__LINE__);
    CHECK((b.model.mm1 & 1u << 29) && b.model.mmcx == 8);
    CHECK(!sm8750_mm_votes_update(&video, SM8750_MM_ALL, none));
    CHECK(!(b.model.mm1 & 1u << 29) && b.model.mmcx == 8);          // the display's level stays
}

static void ring()
{
    Ring r;
    const int a = r.queue(), b = r.queue();
    CHECK(a == 0 && b == 1 && r.newest() == Ring::kNone && r.hold() == Ring::kNone);
    r.done(a);
    CHECK(r.queue() == 2 && r.hold() == a);
    r.done(b);                                                      // a is held, b newest, 2 queued
    CHECK(r.queue() == 3 && r.newest() == b);
    r.done(2);                                                      // b was never looked at: free again
    CHECK(r.queue() == b && r.queue() == Ring::kNone);
    CHECK(r.hold() == 2);
    CHECK(r.queued() == 2 && r.queued(0) == 3 && r.queued(1) == b);
    r.again(3);
    CHECK(r.queued(0) == b && r.queued(1) == 3);
    r.done(3);
    CHECK(r.queue() != 2);
}

static void turns()
{
    // The panel upright: Android's own numbers. The panel turned: as the tablet lies on its long edge.
    CHECK(uprightTurn(0, 0) == 3 && uprightTurn(1, 0) == 1);
    CHECK(kSlotBytes % 0x4000 == 0 && frameBytes(kCameras[1]) + 64 <= kSlotBytes);
}

int main(int argc, char **argv)
{
    verbose = argc > 1 && !strcmp(argv[1], "-v");
    ring();
    turns();
    levelOne();
    arbiter();
    bars();
    program();
    light();
    focus();
    trouble();
    failures();
    votes();
    printf("camera: all tests passed\n");
}

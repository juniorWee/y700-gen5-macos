// SPDX-License-Identifier: BSD-2-Clause-Patent
// The driver against a model of the hardware: registers with clocks that must run, an I2C switch on two pins, a PHY that locks when it is set up,
// a monitor behind the AUX channel that trains only with the right levels and patterns, a display controller that counts frames. The model stops
// the test when a block without clock is touched, as the tablet would. The sound driver is a few lines that say when the DSP sends.
#define BALDUR_DP_MODEL 1
#include "../BaldurDpDirect.h"
#include "../BaldurDpEngine.h"
#include "../BaldurDpPretend.h"
#include <assert.h>
#include <functional>
#include <map>
#include <set>
#include <stdarg.h>
#include <string.h>
#include <string>
#include <vector>

static bool verbose;
static std::string logged;
static void check(bool ok, int line, const char *what)
{
    if (ok) return;
    fprintf(stderr, "%s\nline %d: %s\n", logged.c_str(), line, what);
    exit(1);
}
#define CHECK(x) check(bool(x), __LINE__, #x)

void dp_log(const char *format, ...)
{
    char text[700];
    va_list a;
    va_start(a, format);
    vsnprintf(text, sizeof text, format, a);
    va_end(a);
    logged += std::string(text) + "\n";
    if (verbose) printf("Dp: %s\n", text);
}
void dp_flush(void) {}

// ---- the model -----------------------------------------------------------------------------------------------------------------------

struct Sink {
    std::map<uint32_t, uint8_t> dpcd;
    std::vector<uint8_t> edid;
    unsigned worksRate = 3, worksLanes = 4, needVoltage = 2, needEmphasis = 1, worksPattern = 4, defers = 1, segment = 0, offset = 0;
    bool never = false, dead = false, clockNever = false;
};

constexpr uint64_t bankAt(unsigned b) {return 0x15000000 + (128 + b) * 0x1000;}
constexpr uint64_t kBank = bankAt(2), kOwnBank = bankAt(77);        // the bank the display's stream is routed to, as found on the tablet; the free one it moves to
constexpr uint32_t kFormat = 0x400, kControlRead = Translation::kControl & ~0x1000u;   // the fault word's read-only bit, set in every bank; the control word as this SMMU keeps it (log 166)

struct Model {
    std::map<uint64_t, uint32_t> r;
    uint64_t us = 0, steps = 0, frameStart = 0;
    uint32_t aux = 0, auxTicks = 0;
    std::vector<uint8_t> out, in;
    size_t inAt = 0;
    bool reading = false, underrunning = false, frozen = false, translated = false, busyIntf = false;
    bool direct = false;                                            // the test gave the engine a table: the display stream's bank may be written
    unsigned tlbInvalidations = 0, tlbSyncs = 0, globalInvalidations = 0, globalSyncs = 0, routeWrites = 0;
    std::function<void()> beforeRoute;                              // a test's hand on the SMMU while the own bank is set up (at its first TLB wait)
    uint32_t tlbAsid = 0;
    uint32_t pending[4] = {}, pendingFrame[4] = {}, showing[4] = {};   // each DMA pipe: the address flushed and when; the one it reads
    bool pendingSet[4] = {};
    Sink sink;
    std::function<void()> tick;
    std::function<void(uint64_t, uint32_t)> wrote;
    // switch
    uint8_t fsa[256] = {};
    int bit = 0, byteNo = 0;
    uint8_t shift = 0, reg = 0;
    bool acking = false, begun = false, moreWanted = false, readBack = false, sdaOut = true, lastSda = true, lastScl = true, active = false, noSwitch = false;

    Model()
    {
        fsa[0] = 0x09, fsa[4] = 0x98, fsa[5] = 0x18;
        r[kGccDisp + kDispAhb] = 1;
        r[kDispCc + kCcDomain] = kDomainOn;
        r[kDispCc + kCcAhb] = r[kDispCc + kCcMdp] = 1;
        for (uint32_t at : {kCcAux, kCcLink, kCcLinkIntf, kCcPixel}) r[kDispCc + at] = kBranchOff;
        r[kGccUsb + kUsbDomain] = 1;
        r[kGccUsbAux + kUsbAux] = r[kGccUsbAux + kUsbComAux] = kBranchOff;
        r[kPins + 52 * kPinStride] = r[kPins + 53 * kPinStride] = 0x207 & ~0x200u;
        // The panel on path 0: interfaces 1 and 2, mixers 0-3, pipes DMA 0, VIG 0, with its own values everywhere
        r[kMdp + 0x1f000 + 0xf4] = 6;
        r[kMdp + 0x1f000 + 0x130] = 0xf;
        r[kMdp + 0x1f000 + 0x12c] = r[kMdp + 0x1f000 + 0xfc] = 0x10000 | 1;
        r[kMdp + 0x2b000 + 0x1078] = 0x1234;
        // The apps SMMU as log 162 shows it: 122 match entries, 81 banks of 4 KiB from page 128 on; entry 2 covers the display's stream 0x800 (mask 0x2)
        // and routes it to bank 2, stage 1, translation off. The touch driver routes its streams 0x536 and 0x523 (entries 0 and 1) to that bank too, as
        // the one that passes addresses unchanged (the Wi-Fi and audio drivers follow it); the USB driver translates on bank 78 (entry 119, ASID 5),
        // the sensors on bank 40 (entries 90 and 91), the boot loader's stream 0x60 on bank 79 (entry 121)
        r[0x15000020] = 0xf800067a;
        r[0x15000024] = 0x60000051;
        r[0x15000800 + 4 * 2] = 0x80020800;
        r[0x15000c00 + 4 * 2] = 0x00000002;
        r[0x15001000 + 4 * 2] = 0x1f000;
        r[kBank] = 0xe0;
        r[kBank + 0x58] = r[kOwnBank + 0x58] = r[bankAt(78) + 0x58] = kFormat;
        r[0x15000800 + 4 * 0] = 0x80000536, r[0x15000c00 + 4 * 0] = 2;
        r[0x15000800 + 4 * 1] = 0x80000523, r[0x15000c00 + 4 * 1] = 2;
        r[0x15000800 + 4 * 119] = 0x80000040, r[0x15000c00 + 4 * 119] = 78, r[0x15001000 + 4 * 78] = 0x1f000, r[bankAt(78)] = 0x27, r[bankAt(78) + 0x24] = 5u << 16;
        r[0x15000800 + 4 * 121] = 0x80000060, r[0x15000c00 + 4 * 121] = 79, r[0x15001000 + 4 * 79] = 0x1f300, r[bankAt(79)] = 0x61;
        r[0x15000800 + 4 * 90] = 0x80201043, r[0x15000c00 + 4 * 90] = 40;
        r[0x15000800 + 4 * 91] = 0x80801003, r[0x15000c00 + 4 * 91] = 40, r[0x15001000 + 4 * 40] = 0x1f000, r[bankAt(40)] = 0x27, r[bankAt(40) + 0x24] = 9u << 16;
        foundWords();
    }
    std::map<uint64_t, uint32_t> found;
    void foundWords()
    {
        for (uint32_t at = 0; at < 0x4000; at += 4) if (!r.count(kPhy + at)) r[kPhy + at] = at % 251;
        for (uint32_t at = 0; at < 0x100; at += 4) r[kLink + at] = 0, r[kPixel + at] = 0;
        r[kPhy + kComMode] = 1;
    }

    bool running(uint32_t branch) {return !(r[kDispCc + branch] & kBranchOff);}
    bool phyOn() {return (r[kGccUsb + kUsbDomain] & kDomainOn) && !(r[kGccUsbAux + kUsbAux] >> 31) && !(r[kGccUsbAux + kUsbComAux] >> 31);}
    [[noreturn]] void stopped(const char *what, uint64_t at)
    {
        fprintf(stderr, "%s\nthe machine stops: %s %llx\n", logged.c_str(), what, (unsigned long long)at);
        exit(1);
    }
    void clocked(uint64_t at)
    {
        if (at >= kAhb && at < kAhb + 0x400 && !running(kCcAux)) stopped("controller without clock", at);
        if (at >= kLink && at < kLink + 0x400 && !(running(kCcLink) && running(kCcLinkIntf))) stopped("link block without clock", at);
        if (at >= kPixel && at < kPixel + 0x400 && !(running(kCcLink) && running(kCcPixel))) stopped("pixel block without clock", at);
        if (at >= kPhy && at < kPhy + 0x4000 && !phyOn()) stopped("PHY without clock", at);
        if (at >= 0x15000000 && at < 0x15010000) (void)0;
    }

    // --- I2C slave on GPIO 52 / 53
    bool level(unsigned pin)
    {
        const uint32_t c = r[kPins + pin * kPinStride];
        const bool driven = (c & 1u << 9) && !(r[kPins + pin * kPinStride + 4] & 2);
        return !driven && (pin == 53 || sdaOut);
    }
    void sample(bool master)                                        // clock rises
    {
        if (acking) {if (readBack) moreWanted = !master;}
        else if (!readBack) shift = uint8_t(shift << 1 | master), ++bit;
        else ++bit;
    }
    void advance()                                                  // clock falls
    {
        if (!acking && bit < 8) {
            if (readBack) sdaOut = fsa[reg] >> (7 - bit) & 1;
            return;
        }
        if (!acking) {                                              // the ninth bit begins
            acking = true;
            if (readBack) {sdaOut = true; return;}
            if (byteNo == 0) active = shift >> 1 == kSwitchAddress;
            else if (byteNo == 1) reg = shift;
            else fsa[reg++] = shift;
            sdaOut = !active;
            return;
        }
        acking = false;
        bit = 0;
        sdaOut = true;
        if (readBack) {
            ++reg;
            if (!moreWanted) active = false;
        } else if (byteNo == 0 && (shift & 1)) readBack = true;
        ++byteNo;
        if (active && readBack) sdaOut = fsa[reg] >> 7;
    }
    void wires()
    {
        if (noSwitch) return;
        const bool scl = level(53), master = !(r[kPins + 52 * kPinStride] & 1u << 9);
        if (scl && lastScl && master != lastSda) {                  // start or stop
            active = !master;
            begun = active;
            bit = byteNo = 0, shift = 0, acking = readBack = false, sdaOut = true;
        } else if (active && scl && !lastScl) sample(master);
        else if (active && !scl && lastScl) {
            if (begun) begun = false;
            else advance();
        }
        lastSda = master;
        lastScl = scl;
    }

    // --- the monitor
    bool phyLocked() {return phyOn() && (r[kPhy + kComMode] & 2) && (r[kPhy + kPhyPower] & 0x65) == 0x65 && r[kPhy + kResetSm] == 0x20;}
    unsigned laneCount() {return ((r[kLink + kConfig] >> 4) & 3) + 1;}
    unsigned rateNow()
    {
        for (unsigned i = 0; i < 4; ++i)
            if (r[kPhy + kSerdes + 0x3c] == kSerdesRate[i][0]) return i;
        return 9;
    }
    void linkStatus()
    {
        const bool clocks = running(kCcLink) && running(kCcLinkIntf);
        const unsigned lanes = sink.dpcd[0x101] & 0x1f, rate = rateNow();
        bool cr = clocks && phyLocked() && !sink.never && lanes && rate < 4 && sink.dpcd[0x100] == kBandwidthCode[rate] && lanes == laneCount() && rate <= sink.worksRate &&
                  (r[kLink + kMainLink] & 1);
        const uint8_t set = sink.dpcd[0x103];
        cr = cr && (set & 3) >= sink.needVoltage && !sink.clockNever;
        const unsigned state = r[kLink + kState], pattern = sink.dpcd[0x102] & 0xf;
        if (!(sink.dpcd[0x102] & 0xf) && state == 0x80) return;     // trained and showing: stays
        const bool eq = cr && lanes <= sink.worksLanes && (set >> 3 & 3) >= sink.needEmphasis && (pattern == 7 ? 4 : pattern) <= sink.worksPattern &&
                        ((pattern == 7 && state == 8) || (pattern == 3 && state == 4) || (pattern == 2 && state == 2));
        const uint8_t each = uint8_t((cr ? 1 : 0) | (eq ? 6 : 0));
        const uint8_t wish = uint8_t(sink.needVoltage | (cr ? sink.needEmphasis : 0) << 2);
        sink.dpcd[0x202] = uint8_t(each | (lanes > 1 ? each << 4 : 0));
        sink.dpcd[0x203] = lanes > 2 ? uint8_t(each | each << 4) : 0;
        sink.dpcd[0x204] = eq;
        sink.dpcd[0x206] = sink.dpcd[0x207] = uint8_t(wish | wish << 4);
    }
    unsigned transfers = 0;
    void auxGo(uint32_t control)
    {
        ++transfers;
        uint32_t &status = r[kAhb + kInterrupts];
        const bool path = (fsa[4] & 0x60) == 0x60 && fsa[5] == (r[kPhy + kComTypeC] & 1 ? 0x78 : 0x18) && (r[kPhy + kPhyPower] & 0x65) == 0x65 && (r[kPhy + kComMode] & 2) &&
                          r[kPhy + kPhyAux + 4] == 0x13 && r[kPhy + kPhyAux + 0x24] == 0x03;
        if (!path || sink.dead || out.size() < 4) {
            status |= 1u << 9;
            out.clear();
            return;
        }
        if (sink.defers && transfers % 5 == 0) {
            status |= 1u << 12;
            out.clear();
            return;
        }
        const bool native = !(control & 0x100), rd = out[0] & 0x10;
        const uint32_t at = uint32_t(out[0] & 0xf) << 16 | uint32_t(out[1]) << 8 | out[2], n = out[3] + 1u;
        in.assign(1, 0);
        if (native) {
            if (rd && at < 0x210 && at + n > 0x202) linkStatus();
            for (uint32_t i = 0; i < n; ++i)
                if (rd) in.push_back(sink.dpcd[at + i]);
                else sink.dpcd[at + i] = out.at(4 + i);
        } else if (at == 0x30) sink.segment = out.at(4);
        else if (at == 0x50 && !rd) sink.offset = out.at(4);
        else if (at == 0x50)
            for (uint32_t i = 0; i < n; ++i) {
                const size_t k = sink.segment * 256 + sink.offset++;
                in.push_back(k < sink.edid.size() ? sink.edid[k] : 0xff);
            }
        if (!native && at == 0x50 && rd && sink.offset % 128 == 0) sink.segment = 0;
        status |= 1u << 3;
        inAt = 0;
        out.clear();
    }

    uint32_t frameUs()
    {
        const uint32_t clocks = r[kMdp + Scan::kIntf + 0x0c], khz = pixelKhz();
        return clocks && khz ? uint32_t(uint64_t(clocks) * 1000 / khz) : 16667;
    }
    uint32_t pixelKhz()
    {
        const uint32_t cfg = r[kDispCc + kCcPixelRoot + 4], m = r[kDispCc + kCcPixelRoot + 8], n = (~r[kDispCc + kCcPixelRoot + 0xc] & 0xffff) + m, rate = rateNow();
        if (rate > 3) return 0;
        return cfg & 0x2000 ? uint32_t(uint64_t(kPixelSourceKhz[rate]) * m / n) : kPixelSourceKhz[rate];
    }
    bool engine() {return (r[kMdp + Scan::kIntf] & 1) && running(kCcPixel) && !frozen;}

    uint32_t load(uint64_t at)
    {
        if (at == kOwnBank + 0x7f4 && beforeRoute) {const auto f = beforeRoute; beforeRoute = nullptr; f();}
        clocked(at);
        if (at == kAhb + kAuxData) {
            const uint32_t v = inAt < in.size() ? uint32_t(in[inAt]) << 8 | uint32_t(inAt ? inAt - 1 : 0) << 16 : 0;
            ++inAt;
            return v;
        }
        if (at == kPins + 52 * kPinStride + 4) return (r[at] & ~1u) | level(52);
        if (at == kPins + 53 * kPinStride + 4) return (r[at] & ~1u) | level(53);
        if (at == kPhy + kClockReady) return phyLocked();
        if (at == kPhy + kCmnStatus) return phyLocked() ? 3 : 0;
        if (at == kPhy + kPhyStatus) return phyLocked() && (r[kPhy + kPhyConfig] & 0x19) ? 3 : 0;
        if (at == kLink + kReadyBits) return r[kLink + kState] << 3 | (r[kLink + kState] == 0x80);
        if (at == kMdp + Scan::kFrameCount) {
            if (engine()) r[at] = uint32_t((us - frameStart) / frameUs());
            return r[at];
        }
        if (at == kMdp + Scan::kStatus) return underrunning && engine() ? 1u << 24 : 0;
        if (at >= kMdp + 0x1f000 && at < kMdp + 0x25000 && (at & 0xfff) == 0x18 && engine()) r[at] = 0;
        if (at >= kMdp + Scan::kDma && at < kMdp + Scan::kDma + 4 * Scan::kDmaStep && (at - kMdp - Scan::kDma) % Scan::kDmaStep == 0x1064) {
            const unsigned i = unsigned((at - kMdp - Scan::kDma) / Scan::kDmaStep);   // the address a pipe reads: the flushed one from the next frame on
            if (pendingSet[i] && load(kMdp + Scan::kFrameCount) != pendingFrame[i]) showing[i] = pending[i], pendingSet[i] = false;
            return showing[i];
        }
        return r[at];
    }
    void store(uint64_t at, uint32_t v)
    {
        clocked(at);
        if (wrote) wrote(at, v);
        // The panel's blocks are only read.
        if (at >= kMdp && at < kMdp + kMdpBytes) {
            const uint32_t o = uint32_t(at - kMdp);
            const bool panel = (o >= 0x1f000 && o < 0x20000) || (o >= 0x103000 && o < 0x123000) || (o >= 0x97000 && o < 0xa0000) || (o >= 0x2b000 && o < 0x4f000) ||
                               (o >= 0x18e000) || (o >= 0x163000 && o < 0x165000);
            if (panel) stopped("the panel's register is written", at);
            if (o == Scan::kStatusClear) {CHECK(v == 1u << 24); return;}
        }
        if (at >= 0x15000000 && at < 0x15100000) {               // only the stream's own bank (77), its attribute words, the stream's route and the two
            const uint64_t b = kOwnBank;                         // global TLB words, and only when a table was given; bank 2 and the others are never written
            const bool inBank = at >= b && at < b + 0x1000;
            const bool global = at == 0x15001000 + 4 * 77 || at == 0x15001800 + 4 * 77 || at == 0x15000c00 + 4 * 2 || at == 0x15000068 || at == 0x15000070;
            if (!direct || !(inBank || global)) stopped("SMMU written", at);
            if (at == b + 0x20) CHECK(r[b + 0x30] == Translation::kTcr && r[b + 0x10] == Translation::kTcr2 && r[0x15001800 + 4 * 77] == 1);   // controls before the table
            if (at == 0x15000c00 + 4 * 2) {                      // the bank is complete and on before the route moves
                CHECK(v == 77 && r[kOwnBank] == kControlRead && r[kOwnBank + 0x20] == 0x23456000 && r[kOwnBank + 0x30] == Translation::kTcr && r[kOwnBank + 0x38] == 0x44);
                ++routeWrites;
            }
            if (at == 0x15000068) {CHECK(v == 0xffffffffu); ++globalInvalidations; return;}   // never zero: Qualcomm's hypervisor drops that store
            if (at == 0x15000070) {CHECK(v == 0xffffffffu); ++globalSyncs; return;}
            if (at == b) {r[at] = v & ~0x1000u; return;}         // bit 12 is not kept on this SMMU (log 166)
            if (at == b + 0x58) {r[at] &= ~(v & ~kFormat); return;}   // write to clear, the FORMAT bit stays
            if (at == b + 0x610) {++tlbInvalidations, tlbAsid = v; return;}
            if (at == b + 0x7f0) {CHECK(v == 0xffffffffu); ++tlbSyncs; return;}
        }
        if (at >= kMdp + 0x1f000 && at < kMdp + 0x25000 && (at & 0xfff) == 0x18)
            for (unsigned i = 0; i < 4; ++i)
                if (v & 1u << Scan::kDmaFlush[i]) pending[i] = r[kMdp + Scan::kDma + i * Scan::kDmaStep + 0x104c], pendingFrame[i] = load(kMdp + Scan::kFrameCount), pendingSet[i] = true;
        if (at == kAhb + kAuxData) {
            if (v & 0x80000000u) {if (v & 1) {inAt = 0; return;} out.clear();}
            out.push_back(uint8_t(v >> 8));
            return;
        }
        if (at == kAhb + kInterrupts) {                             // acknowledge: status bits one lower
            r[at] &= ~((v >> 1) & kEverySignal);
            return;
        }
        if (at == kAhb + kInterrupts2) {r[at] &= ~((v >> 1) & 0x249); return;}
        if (at == kAhb + kPhyControl && (v & 1)) {                  // takes the PHY's AUX part along, as seen
            r[kPhy + kPhyPower] = 0;
            r[kPhy + kPhyAux + 4] = 0;
        }
        if (at == kMdp + Scan::kIntf && (v & 1)) frameStart = us;
        if (at == kMdp + Scan::kIntf) (void)load(kMdp + Scan::kFrameCount);
        r[at] = v;
        if (at == kAhb + kAuxTransfer && (v & 0x200)) auxGo(v);
        if (at == kLink + kState && v == 0x80) r[kAhb + kInterrupts2] |= 1;
        if (at == kLink + kState && v == 0x100) r[kAhb + kInterrupts2] |= 8;
        for (uint32_t b : {kCcAux, kCcLink, kCcLinkIntf, kCcPixel})
            if (at == kDispCc + b) r[at] = v & 1 ? v & ~kBranchOff : v | kBranchOff;
        for (uint32_t root : {kCcAuxRoot, kCcLinkRoot, kCcPixelRoot})
            if (at == kDispCc + root) r[at] = v & ~1u;
        if (at == kGccUsb + kUsbDomain) r[at] = v & 1 ? v & ~kDomainOn : v | kDomainOn;
        if (at == kGccUsbAux + kUsbAux || at == kGccUsbAux + kUsbComAux) r[at] = v & 1 && (r[kGccUsb + kUsbDomain] & kDomainOn) ? v & ~kBranchOff : v | kBranchOff;
        if (at == kPins + 52 * kPinStride || at == kPins + 53 * kPinStride) wires();
    }
};

static Model *model;
uintptr_t dp_map(uint64_t pa, uint32_t) {return uintptr_t(pa);}
// The panel's sleep stops the display controller's clock: nothing of it may be touched unless it was asked for (baldur_controller_use).
static int controllerUsers;
static void needsClock(uint64_t at) {if (at >= kMdp && at < kPixel + 0x1000) CHECK(controllerUsers == 1);}
uint32_t ld32(uintptr_t at) {needsClock(at); return model->load(at);}
void st32(uintptr_t at, uint32_t v) {needsClock(at), model->store(at, v);}
// The lock that this driver shares with the light ring's (package/BaldurDrivers).
static bool sideTaken, sideKept;
static unsigned sideTakes;
extern "C" bool baldur_side_bus_take(unsigned ms)
{
    CHECK(!sideTaken);
    if (sideKept) return dp_pause(ms * 1000), false;
    ++sideTakes;
    return sideTaken = true;
}
extern "C" void baldur_side_bus_give(void)
{
    CHECK(sideTaken);
    sideTaken = false;
}

void dp_pause(uint32_t us)
{
    model->us += us;
    ++model->steps;
    if (model->tick) model->tick();
}
uint64_t dp_ms(void) {return model->us / 1000;}

// ---- a machine with driver -------------------------------------------------------------------------------------------------------------

static void sum(uint8_t *block)
{
    uint8_t s = 0;
    block[127] = 0;
    for (int i = 0; i < 127; ++i) s = uint8_t(s + block[i]);
    block[127] = uint8_t(-s);
}
static void detailed(uint8_t *d, const Mode &m)
{
    const uint32_t hb = m.hfp + m.hsw + m.hbp, vb = m.vfp + m.vsw + m.vbp, k = m.khz / 10;
    const uint8_t v[18] = {uint8_t(k), uint8_t(k >> 8), uint8_t(m.w), uint8_t(hb), uint8_t((m.w >> 8) << 4 | hb >> 8), uint8_t(m.h), uint8_t(vb), uint8_t((m.h >> 8) << 4 | vb >> 8),
                           uint8_t(m.hfp), uint8_t(m.hsw), uint8_t((m.vfp & 15) << 4 | (m.vsw & 15)), uint8_t((m.hfp >> 8) << 6 | (m.hsw >> 8) << 4 | (m.vfp >> 4) << 2 | m.vsw >> 4),
                           0x58, 0x2c, 0x21, 0, 0, uint8_t(0x18 | (m.vneg ? 0 : 4) | (m.hneg ? 0 : 2))};
    memcpy(d, v, 18);
}
static std::vector<uint8_t> monitorEdid(const Mode &preferred, std::vector<uint8_t> vics)
{
    std::vector<uint8_t> e(256);
    memcpy(e.data(), kEdidHeader, 8);
    e[8] = 0x10, e[9] = 0xac, e[10] = 0x34, e[11] = 0x12;
    e[12] = 'S', e[13] = 'E', e[14] = 'C', e[15] = 'R';             // a serial number: must never be in the log
    e[18] = 1, e[19] = 4, e[21] = 60, e[22] = 34, e[35] = 0x21, e[36] = 8;
    for (int i = 38; i < 54; ++i) e[i] = 1;
    e[38] = 0x81, e[39] = 0x80;                                     // 1280x1024 at 60
    detailed(&e[54], preferred);
    const uint8_t range[18] = {0, 0, 0, 0xfd, 0, 23, 76, 15, 140, 60, 0, 10, 32, 32, 32, 32, 32, 32}, name[18] = {0, 0, 0, 0xfc, 0, 'T', 'E', 'S', 'T', ' ', '1', 10, 32, 32, 32, 32, 32, 32};
    const uint8_t serial[18] = {0, 0, 0, 0xff, 0, 'S', 'E', 'C', 'R', 'E', 'T', '7', 10, 32, 32, 32, 32, 32};
    memcpy(&e[72], range, 18), memcpy(&e[90], name, 18), memcpy(&e[108], serial, 18);
    e[126] = 1;
    e[128] = 2, e[129] = 3, e[130] = uint8_t(5 + vics.size()), e[132] = uint8_t(0x40 | vics.size());
    for (size_t i = 0; i < vics.size(); ++i) e[133 + i] = vics[i];
    sum(&e[0]), sum(&e[128]);
    return e;
}
static Mode vic(unsigned n)
{
    for (const Known &k : kKnown) if (k.vic == n) return ofKnown(k);
    abort();
}

struct Machine {
    Model m;
    PlugLine line = {};
    Engine *e = new Engine();
    unsigned connects = 0, disconnects = 0, clears = 0, holds = 0, releases = 0;
    bool drawing = false, refuse = false;
    std::vector<std::pair<unsigned, unsigned>> sizes;
    std::map<uint64_t, uint32_t> before;

    explicit Machine(unsigned level = 2, int mode = 0, bool narrow = false, unsigned test = 0)
    {
        model = &m;
        logged.clear();
        m.sink.dpcd = {{0, 0x14}, {1, 0x1e}, {2, 0xc4}, {3, 0x81}, {5, 0}, {0xe, 0}, {0x200, 1}};
        m.sink.edid = monitorEdid(vic(97), {16, 4, 95, 0x90});
        line.enabled = true;
        e->display = {this,
                      [](void *c, const ModeList &l, unsigned i, const uint8_t *, uint32_t) {
                          Machine *s = static_cast<Machine *>(c);
                          CHECK(!s->drawing);
                          if (s->refuse) return false;
                          s->drawing = true, ++s->connects, s->sizes.push_back({l.mode[i].w, l.mode[i].h});
                          return true;
                      },
                      [](void *c) {static_cast<Machine *>(c)->drawing = false, ++static_cast<Machine *>(c)->disconnects;},
                      [](void *c, const Mode &) {CHECK(!static_cast<Machine *>(c)->drawing); ++static_cast<Machine *>(c)->clears; return true;},
                      [](void *c) {static_cast<Machine *>(c)->drawing = false, ++static_cast<Machine *>(c)->holds;},
                      [](void *c) {static_cast<Machine *>(c)->drawing = static_cast<Machine *>(c)->e->wantedMode < 0, ++static_cast<Machine *>(c)->releases;}};
        CHECK(e->link.open() && e->scan.open());
        controllerUsers = 0;
        e->controller = [](bool on) {controllerUsers += on ? 1 : -1;};
        e->begin(&line, level, mode, narrow, test);
        before = settings();
    }
    ~Machine() {delete e;}
    // Every register that has to be as it was after everything is given back
    std::map<uint64_t, uint32_t> settings()
    {
        std::map<uint64_t, uint32_t> s;
        for (auto &[at, v] : m.r) {

            if (at >= kAhb && at < kPixel + 0x400) continue;        // reset with the controller
            if (at == kMdp + Scan::kFrameCount || (at >= kMdp + 0x1f000 && at < kMdp + 0x25000 && ((at & 0xfff) == 0x18 || (at & 0xfff) == 0x110 || (at & 0xfff) == 0x100)) ||
                at == kMdp + Scan::kIntfClear) continue;
            if (at == kGccUsb + kUsbResetA || at == kGccUsb + kUsbResetB) continue;     // asserted afterwards
            if (m.direct && at >= 0x15000000 && at < 0x15100000) continue;              // translation stays on
            if (at == kPins + kUpsideDown * kPinStride + 4) continue;   // the plug itself

            s[at] = v;
        }
        return s;
    }
    void same()
    {
        auto now = settings();
        for (auto &[at, v] : now) {
            const uint32_t was = before.count(at) ? before[at] : 0;
            if (v != was) {
                fprintf(stderr, "%s\nregister %llx: %x, was %x\n", logged.c_str(), (unsigned long long)at, v, was);
                exit(1);
            }
        }
        CHECK(m.fsa[4] == 0x98 && m.fsa[5] == 0x18);
        CHECK(!drawing && connects == disconnects && !controllerUsers);
        CHECK(!m.running(kCcAux) && !m.running(kCcLink) && !m.running(kCcPixel) && !m.phyOn());
    }
    void report(unsigned pins, bool hpd, bool irq = false, unsigned orientation = 0, unsigned vendor = 0xff01, unsigned mux = 2, unsigned port = 0)
    {
        uint8_t b[32] = {0x0c, 0x80, 0, 0, 2, 0, 0, 0, 0x16, 0, uint8_t(vendor), uint8_t(vendor >> 8), uint8_t(port), uint8_t(orientation), uint8_t(mux)};
        b[18] = uint8_t(vendor), b[19] = uint8_t(vendor >> 8);
        b[20] = uint8_t(pins | (hpd ? 0x40 : 0) | (irq ? 0x80 : 0));
        m.r[kPins + kUpsideDown * kPinStride + 4] = orientation & 1;
        line.receive(b, sizeof b);
    }
    void pull() {report(0, false, false, 0, 0xff00, 1);}
    void run(uint32_t ms)
    {
        const uint64_t end = m.us + uint64_t(ms) * 1000;
        while (m.us < end) dp_pause(e->step() * 1000);
    }
    bool says(const char *text) const {return logged.find(text) != std::string::npos;}
};

// ---- tests -----------------------------------------------------------------------------------------------------------------------------

static void edidTests()
{
    ModeList l;
    {   // the one BaldurDp.cpp pretends
        std::vector<uint8_t> p(256);
        pretendEdid(p.data());
        CHECK(readEdid(p.data(), 256, l));
        const int best = pickMode(l, 3, 4, 0, 5120, false);
        CHECK(!strcmp(l.name, "PRETEND 4K") && !strcmp(l.maker, "BAL") && l.widthMm == 597 && best == 0 && l.mode[0].w == 3840 && l.mode[0].h == 2160 && l.mode[0].preferred);
        CHECK(l.mode[0].millihertz > 59900 && l.mode[0].millihertz < 60100 && l.mode[1].w == 2560 && l.mode[1].h == 1440 && l.count >= 14 && !l.dropped);
    }
    auto e = monitorEdid(vic(16), {0x90, 4, 97, 20});
    CHECK(readEdid(e.data(), 256, l));
    CHECK(!strcmp(l.name, "TEST 1") && !strcmp(l.maker, "DEL") && l.product == 0x1234 && l.widthMm == 0x258 && l.heightMm == 0x12c);
    CHECK(l.mode[0].w == 1920 && l.mode[0].preferred && l.mode[0].millihertz == 60000 && l.mode[0].hfp == 88 && l.mode[0].vsw == 5 && !l.mode[0].hneg);
    unsigned sizes = 0;
    for (unsigned i = 0; i < l.count; ++i) sizes |= (l.mode[i].w == 1280 && l.mode[i].h == 1024 ? 1 : 0) | (l.mode[i].h == 480 ? 2 : 0) | (l.mode[i].w == 1024 ? 4 : 0) | (l.mode[i].w == 3840 ? 8 : 0);
    CHECK(sizes == 15);
    CHECK(pickMode(l, 1, 2, 0, 5120, false) == 0);                  // 1080p60 on HBR x2: 3.56 of 4.32 Gbit/s
    CHECK(pickMode(l, 0, 1, 0, 5120, false) > 0);                   // not on one slow lane
    e[127] ^= 1;
    CHECK(!readEdid(e.data(), 256, l));
    e[127] ^= 1, e[0] = 1;
    CHECK(!readEdid(e.data(), 256, l) && !readEdid(e.data(), 100, l));
    // 4K60: four lanes HBR2 or HBR3 carry it, two lanes HBR3 do not; there 4K30 is next, or 1080p60 when that is asked for.
    e = monitorEdid(vic(97), {16, 95});
    CHECK(readEdid(e.data(), 256, l));
    int i = pickMode(l, 2, 4, 0, 5120, false);
    CHECK(i >= 0 && l.mode[i].khz == 594000);
    i = pickMode(l, 3, 2, 0, 5120, false);
    CHECK(i >= 0 && l.mode[i].w == 1920 && l.mode[i].millihertz == 60000 && (l.mode[0].refused & kNoLink));     // 60 Hz goes before size
    i = pickMode(l, 3, 4, 0, 5120, true);
    CHECK(i >= 0 && l.mode[i].w == 1920);
    i = pickMode(l, 3, 4, 340000, 5120, false);
    CHECK(i >= 0 && l.mode[i].w == 1920 && (l.mode[0].refused & kNoTmds));
    i = pickMode(l, 3, 4, 0, 2560, false);
    CHECK(i >= 0 && l.mode[i].w == 1920 && (l.mode[0].refused & kNoWidth));
    // Garbage in every byte must never leave the arrays (sanitizers look) nor give an impossible timing.
    uint32_t seed = 1;
    for (int round = 0; round < 40000; ++round) {
        std::vector<uint8_t> g = monitorEdid(vic(97), {16, 95, 4, 0x90});
        g.resize(384);
        g[126] = 2;
        if (round & 1) g[128] = 0x70;
        for (int k = 0; k < 12; ++k) seed = seed * 1103515245 + 12345, g[8 + (seed >> 8) % 376] = uint8_t(seed >> 20);
        sum(&g[0]), sum(&g[128]), sum(&g[256]);
        if (!readEdid(g.data(), 384, l)) continue;
        for (unsigned k = 0; k < l.count; ++k) CHECK(l.mode[k].w && l.mode[k].h && l.mode[k].hsw && l.mode[k].htot() < 16384 && l.mode[k].khz);
        i = pickMode(l, 3, 4, 0, 5120, false);
        if (i >= 0) {
            (void)transferUnit(l.mode[i], 3, 4);
            (void)Scan::timing(l.mode[i]);
        }
    }
    uint8_t did[256] = {};
    memcpy(did, monitorEdid(vic(16), {}).data(), 128);
    did[128] = 0x70, did[129] = 0x20, did[130] = 23, did[133] = 0x22, did[135] = 20;
    // 5120x2160 at 60 Hz with reduced blanking: 5280 x 2222, 703.9 MHz
    const uint32_t k = 703930 - 1;
    const uint8_t t[20] = {uint8_t(k), uint8_t(k >> 8), uint8_t(k >> 16), 0, uint8_t(5119), 5119 >> 8, 159, 0, 47, 0x80, 31, 0, uint8_t(2159), 2159 >> 8, 61, 0, 2, 0, 9, 0};
    memcpy(did + 136, t, 20);
    sum(did), sum(did + 128);
    CHECK(readEdid(did, 256, l));
    CHECK(l.mode[l.count - 1].w == 5120 && l.mode[l.count - 1].htot() == 5280 && l.mode[l.count - 1].vtot() == 2222 && l.mode[l.count - 1].millihertz / 1000 == 60);
}

static void numberTests()
{
    // Numbers of Linux's own calculation for the usual timings (drm/msm dp_ctrl.c, run on a host).
    struct {uint32_t khz, w, ht, rate, lanes, tu, vb, vb2;} const k[] = {
#include "tu_rows.inc"
    };
    for (auto &x : k) {
        Mode m = {};
        m.khz = x.khz, m.w = uint16_t(x.w), m.hbp = uint16_t(x.ht - x.w);
        const TransferUnit t = transferUnit(m, x.rate, x.lanes);
        if (t.tu != x.tu || t.boundary != x.vb || t.boundary2 != x.vb2) printf("tu differs: %u kHz %u rate %u lanes %u\n", x.khz, x.w, x.rate, x.lanes), exit(1);
    }
    uint32_t a, b;
    Link::ratio16(148500, 1350000, a, b);
    CHECK(a == 11 && b == 100);
    Link::ratio16(241500, 1350000, a, b);
    CHECK(uint64_t(a) * 1350000 == uint64_t(b) * 241500);
    Link::ratio16(533250 + 1, 1350000, a, b);
    CHECK(a && b <= 0xffff && uint64_t(a) * 1350000 / b + 5 > 533251 && uint64_t(a) * 1350000 / b < 533251 + 5);
    // The timing engine counts the whole frame; one or two pixels a clock.
    Scan::Timing t = Scan::timing(vic(16));
    CHECK(t.hsync == (2200u << 16 | 44) && t.frame == 2200 * 1125 && t.hactive == ((192u + 1919) << 16 | 192) && t.start == 41 * 2200 + 192 && t.end == (1125 - 4) * 2200 - 1 - 88);
    t = Scan::timing(vic(97));
    CHECK(t.hsync == (2200u << 16 | 44) && t.frame == 2200 * 2250 && (t.config2 & 1) && t.start == 90 * 2200 + 280);
}

static void plugTests()
{
    PlugLine l = {};
    uint32_t m[6];
    CHECK(!l.next(m));                                              // level 0: silent
    l.state(true);
    CHECK(!l.next(m));
    l.enabled = true;
    CHECK(l.next(m) && m[0] == 32780 && m[2] == 0x15 && m[3] == 0x10);
    l.sent(false);
    CHECK(l.next(m) && m[3] == 0x10);
    l.sent(true);
    CHECK(!l.next(m));
    uint8_t b[32] = {0x0c, 0x80, 0, 0, 2, 0, 0, 0, 0x16, 0, 1, 0xff, 0, 1, 2, 0, 0, 0, 1, 0xff, 0x44};
    for (int i = 0; i < 40; ++i) l.receive(b, 32);
    CHECK(l.lostReports == 8 && l.acknowledge[0] == 40);
    CHECK(l.next(m) && m[3] == 0x11 && m[4] == 0);
    PlugReport r;
    CHECK(l.take(r) && r.display && r.hpd && r.pins == 4 && r.lanes() == 2 && r.orientation == 1);
    b[20] = 0x43;
    CHECK(decodePlug(b, 32, r) && r.lanes() == 4);
    b[18] = 0;
    CHECK(decodePlug(b, 32, r) && !r.display && !r.lanes());
    CHECK(!decodePlug(b, 20, r));
    b[0] = 0x0a;
    CHECK(!decodePlug(b, 32, r));
}

// Fast pictures that fit one mixer's width: the clock decides (seen on the same tablet as a red screen, MiaM1ku/Y700-5th-Gen-macOS 73aedc2).
static void fastModes()
{
    const struct {uint16_t w, h, hfp, hsw, hbp, vfp, vsw, vbp; unsigned hz, halves;} kinds[] = {
        {2560, 1440, 48, 32, 80, 3, 5, 33, 60, 1}, {2560, 1440, 48, 32, 80, 3, 5, 47, 100, 1}, {2560, 1440, 8, 32, 40, 40, 8, 40, 120, 2},
        {2560, 1440, 48, 32, 80, 3, 5, 77, 144, 2}, {2560, 1440, 48, 32, 80, 3, 5, 93, 165, 2}, {1920, 1080, 48, 32, 80, 3, 5, 56, 144, 1},
        {1920, 1080, 88, 44, 148, 4, 5, 36, 120, 1}, {1920, 1080, 88, 44, 148, 4, 5, 36, 240, 2}};
    for (auto &k : kinds) {
        Mode m = {};
        m.w = k.w, m.h = k.h, m.hfp = k.hfp, m.hsw = k.hsw, m.hbp = k.hbp, m.vfp = k.vfp, m.vsw = k.vsw, m.vbp = k.vbp;
        m.khz = uint32_t(uint64_t(m.htot()) * m.vtot() * k.hz / 1000);
        m.millihertz = k.hz * 1000;
        CHECK(twoMixers(m) == (k.halves == 2) && (!twoMixers(m) || (wideBus(m) && halves(m))));
        Machine x;
        x.m.sink.edid = monitorEdid(vic(16), {16});
        x.report(3, true);
        x.run(8000);
        CHECK(x.drawing && x.e->scan.halves == 1);
        Scan &s = x.e->scan;
        s.stop();
        CHECK(s.start(m, 0xc0000000, m.w * 4u) && s.halves == k.halves);
        for (unsigned i = 0; i < k.halves; ++i) {                   // each pipe and each mixer has its part, and the right one starts there
            const uint32_t part = m.w / k.halves;
            CHECK(x.m.r[kMdp + s.dmaAt(s.dma[i]) + 0x1014] == (uint32_t(m.h) << 16 | part) && x.m.r[kMdp + s.lmAt(s.lm + i) + 4] == (uint32_t(m.h) << 16 | part));
            CHECK(x.m.r[kMdp + s.dmaAt(s.dma[i]) + 0x1020] == i * part && x.m.r[kMdp + s.dmaAt(s.dma[i]) + 0x104c] == 0xc0000000 + i * part * 4);
        }
        s.stop();
    }
    // The two borders, on either side: one mixer up to nine tenths of the clock, and nothing beyond what two can draw, which HBR3 on four lanes would carry.
    Mode m = {};
    ModeList list = {};
    m.w = 2560, m.h = 1440, m.hfp = 48, m.hsw = 32, m.hbp = 80, m.vfp = 3, m.vsw = 5, m.vbp = 33, m.millihertz = 60000, m.preferred = 1;
    m.khz = 478800;
    CHECK(!twoMixers(m));
    m.khz = 478801;
    CHECK(twoMixers(m));
    m.w = 3840, m.h = 2160;
    m.khz = 1064000;
    CHECK(linkCarries(m.khz, 3, 4) && !refusal(list, m, 3, 4, 0, 5120));
    m.khz = 1064001;
    CHECK(linkCarries(m.khz, 3, 4) && refusal(list, m, 3, 4, 0, 5120) == kNoWidth);
}

static void goodDay()
{
    {   // nothing plugged in, or a level that only listens: no register is written
        for (unsigned level : {1u, 2u}) {
            Machine x(level);
            x.run(3000);
            CHECK(x.settings() == x.before);
            if (level == 1) x.report(3, true), x.run(3000), CHECK(x.says("DisplayPort, monitor there"));
            x.same();
            CHECK(!x.m.transfers);
        }
    }
    struct {unsigned pins, orientation, w, lanes; const char *rate;} const kinds[] = {{3, 0, 3840, 4, "HBR3"}, {3, 1, 3840, 4, "HBR3"}, {4, 0, 1920, 2, "HBR3"}, {4, 1, 1920, 2, "HBR3"}, {5, 0, 3840, 4, "HBR3"}};
    for (auto &k : kinds) {
        Machine x;
        x.report(k.pins, true, false, k.orientation);
        x.run(8000);
        CHECK(x.drawing && x.sizes.back().first == k.w && x.e->link.lanes == k.lanes && x.e->link.rate == 3);
        CHECK(!x.says("SECR") && !x.says("SECRET7"));
        CHECK(x.e->scan.halves == (k.w == 3840 ? 2 : 1));
        x.e->scan.show(0xc0000000);
        CHECK(x.e->scan.shown());
        {                                                           // baldur-dp-wait=2: how far the frame is, from the line counter
            uint64_t since = 0, left = 0;
            const uint32_t lines = x.e->scan.lines;
            CHECK(lines >= (k.w == 3840 ? 2160u : 1080u) && lines < 2400 && x.e->scan.period > 16600000 && x.e->scan.period < 16700000);
            x.m.r[kMdp + Scan::kLineCount] = 0xabcd0000u | lines / 4;    // only the lower half is the line
            CHECK(x.e->scan.place(&since, &left) && since + left == x.e->scan.period && since > 4100000 && since < 4200000);
            x.m.r[kMdp + Scan::kLineCount] = lines;
            CHECK(!x.e->scan.place(&since, &left));
            x.m.r[kMdp + Scan::kLineCount] = 0;
            CHECK(x.e->scan.place(&since, &left) && !since);
        }
        CHECK(x.m.r[kMdp + x.e->scan.dmaAt(x.e->scan.dma[0]) + 0x104c] == 0xc0000000);
        if (k.w == 3840) {                                          // the right pipe stands right of the left one, and both mixers know both pipes
            const Scan &s = x.e->scan;
            for (unsigned i = 0; i < 2; ++i) {
                CHECK(x.m.r[kMdp + s.dmaAt(s.dma[i]) + 0x1020] == i * 1920);
                CHECK(x.m.r[kMdp + s.lmAt(s.lm + i) + 0x44] == (s.dma[1] << 8 | s.dma[0]) && x.m.r[kMdp + s.lmAt(s.lm + i)] >> 31 == i);
            }
        }
        if (k.w == 3840) CHECK(x.m.r[kMdp + x.e->scan.dmaAt(x.e->scan.dma[1]) + 0x104c] == 0xc0000000 + 1920 * 4);
        x.report(k.pins, true, false, k.orientation);               // the same again: nothing happens
        x.run(2000);
        CHECK(x.connects == 1);
        x.pull();
        x.run(1000);
        x.same();
        x.report(k.pins, true, false, k.orientation);               // and once more
        x.run(8000);
        CHECK(x.drawing && x.connects == 2);
        x.report(k.pins, false, false, k.orientation);              // the monitor is switched off, the cable stays
        x.run(1000);
        x.same();
    }
}

static void badDays()
{
    {   // works only slower, then only on fewer lanes
        Machine x;
        x.m.sink.worksRate = 1, x.m.sink.worksLanes = 2;
        x.report(3, true);
        x.run(9000);
        CHECK(x.drawing && x.e->link.lanes == 2 && x.e->link.rate == 1 && x.sizes.back().first == 1920);
        x.pull(), x.run(1000), x.same();
    }
    for (unsigned most : {3u, 2u}) {                                // says it knows pattern 4, but only a simpler one works: no slower link for that
        Machine x;
        x.m.sink.worksPattern = most;
        x.report(3, true);
        x.run(9000);
        CHECK(x.drawing && x.e->link.lanes == 4 && x.e->link.rate == 3 && x.e->link.which == most);
        x.pull(), x.run(1000), x.same();
    }
    {   // the clock is never recovered: three times, then quiet
        Machine x;
        x.m.sink.clockNever = true;
        x.report(3, true);
        x.run(60000);
        CHECK(x.e->state == Engine::kGaveUp && !x.connects);
        x.same();
        const unsigned t = x.m.transfers;
        x.run(60000);
        CHECK(x.m.transfers == t);
        x.m.sink.clockNever = false;
        x.pull(), x.report(3, true), x.run(9000);
        CHECK(x.drawing);
    }
    {   // no answer at all
        Machine x;
        x.m.sink.dead = true;
        x.report(3, true), x.run(60000);
        CHECK(x.e->state == Engine::kGaveUp);
        x.same();
    }
    {   // the switch does not answer
        Machine x;
        x.m.noSwitch = true;
        x.report(3, true), x.run(60000);
        CHECK(x.e->state == Engine::kGaveUp && !x.m.transfers);
        x.same();
    }
    {   // the light ring's driver never lets go of the bus: given up in time, the pins untouched
        Machine x;
        const unsigned before = sideTakes;
        sideKept = true;
        x.report(3, true), x.run(60000);
        sideKept = false;
        CHECK(x.e->state == Engine::kGaveUp && !x.m.transfers && sideTakes == before && !sideTaken);
        x.same();
    }
    CHECK(sideTakes > 0 && !sideTaken);
    {   // the display controller is off: nothing at all
        Machine x;
        x.m.r[kDispCc + kCcDomain] = 0;
        x.before = x.settings();
        x.report(3, true), x.run(30000);
        x.same();
    }
    {   // the path of the display controller is taken
        Machine x;
        x.m.r[kMdp + 0x21000 + 0xf4] = 1;
        x.before = x.settings();
        x.report(3, true), x.run(60000);
        CHECK(x.e->state == Engine::kGaveUp && x.says("interface 0 is in use"));
        x.same();
    }
    {   // no EDID: the common sizes
        Machine x;
        x.m.sink.edid.clear();
        x.report(3, true), x.run(9000);
        CHECK(x.drawing && x.sizes.back().first == 1280);
    }
    {   // the big mode underruns: the next one
        Machine x;
        x.m.tick = [&] {x.m.underrunning = x.m.r[kMdp + Scan::kIntf + 0x60] & 1;};
        x.report(3, true), x.run(15000);
        CHECK(x.drawing && x.sizes.back().first == 1920 && x.says("mode 0 does not work"));
        x.m.tick = nullptr;
        x.pull(), x.run(1000), x.same();
    }
    {   // frames stop while a picture is shown
        Machine x;
        x.report(3, true), x.run(8000);
        x.m.frozen = true;
        x.run(1500);
        x.m.frozen = false;
        x.run(9000);
        CHECK(x.drawing && x.holds && x.connects <= 2 && x.says("no frames for a second"));
    }
    {   // the monitor loses step and says so
        Machine x;
        x.report(3, true), x.run(8000);
        x.m.sink.dpcd[0x202] = 0, x.m.sink.dpcd[0x204] = 0;
        x.report(3, true, true), x.run(9000);
        CHECK(x.drawing && x.connects == 1 && x.holds == 1 && x.says("lost step"));
        x.report(3, true, true), x.run(3000);                       // a pulse without a reason
        CHECK(x.connects == 1 && x.holds == 1);
    }
    {   // the same mode again: macOS does not draw a still picture twice, so it must still be there, and be the one that was shown last
        Machine x;
        x.report(3, true), x.run(8000);
        x.e->scan.show(uint32_t(kFrame[1])), x.e->onScreen = 1;     // as baldur_dp_show()
        const unsigned cleared = x.clears;
        const auto reads = [&](unsigned i) {return x.m.r[kMdp + x.e->scan.dmaAt(x.e->scan.dma[i]) + 0x104c];};
        x.m.sink.dpcd[0x202] = 0, x.m.sink.dpcd[0x204] = 0;
        x.report(3, true, true), x.run(9000);
        CHECK(x.drawing && x.holds == 1 && x.releases == 1 && x.clears == cleared && reads(0) == kFrame[1] && reads(1) == kFrame[1] + 1920 * 4);
        x.m.frozen = true, x.run(1500), x.m.frozen = false, x.run(9000);
        CHECK(x.drawing && x.connects <= 2);
        unsigned i = 0;
        while (x.e->list.mode[i].h != 720) ++i;
        const unsigned then = x.clears;
        x.e->wantedMode = int(i), x.run(3000);                      // another size: the old picture does not fit
        CHECK(x.drawing && x.clears == then + 1);
    }
    {   // another wish while the first is carried out: one hold after the other, nothing is drawn between them
        Machine x;
        x.report(3, true), x.run(8000);
        unsigned i = 0;
        while (x.e->list.mode[i].h != 720) ++i;
        bool asked = false;
        x.m.tick = [&] {
            if (!asked && x.holds == 1 && !x.e->scan.running) asked = true, x.e->wantedMode = 0;
            if (asked && x.holds == 1) CHECK(!x.drawing);
        };
        x.e->wantedMode = int(i), x.run(4000);
        CHECK(asked && x.drawing && x.holds == 2 && x.releases == 2 && x.connects == 1 && x.e->chosen == 0);
        x.m.tick = nullptr;
        x.pull(), x.run(1000), x.same();
    }
    {   // a monitor that drops its line whenever its link is trained again, and a macOS that asks for its own mode after every plug
        Machine x;
        unsigned plugs = 0, i = 1;
        uint64_t back = 0;
        bool ran = false;
        x.m.tick = [&] {
            const bool runs = x.m.running(kCcLink);
            if (ran && !runs && x.e->connected && !back) x.report(3, false), back = x.m.us + 500000;
            ran = runs;
            if (back && x.m.us > back) back = 0, x.report(3, true);
            if (x.connects > plugs) plugs = x.connects, x.e->wantedMode = int(i);
        };
        x.report(3, true), x.run(60000);
        CHECK(x.connects <= 3 && x.drawing && x.e->chosen == i && x.e->state == Engine::kShowing && x.says("keeps the link"));
        x.m.tick = nullptr;
        x.pull(), x.run(1000), x.same();
    }
    {   // an adapter without monitor, then with one, then without again
        Machine x;
        x.m.sink.dpcd[5] = 0x11, x.m.sink.dpcd[0x80] = 3, x.m.sink.dpcd[0x81] = 120, x.m.sink.dpcd[0x200] = 0;
        x.report(3, true), x.run(5000);
        CHECK(!x.connects && x.e->state == Engine::kNoMonitor);
        x.m.sink.dpcd[0x200] = 1;
        x.report(3, true, true), x.run(9000);
        CHECK(x.drawing && x.sizes.back().first == 1920);           // 300 MHz TMDS: 1080p60 before 4K30
        x.m.sink.dpcd[0x200] = 0;
        x.report(3, true, true), x.run(1000);
        CHECK(!x.drawing && x.e->state == Engine::kNoMonitor);
        x.pull(), x.run(1000), x.same();
    }
    {   // macOS asks for another mode
        Machine x;
        x.report(3, true), x.run(8000);
        unsigned i = 0;
        while (x.e->list.mode[i].h != 720) ++i;
        const unsigned cleared = x.clears;
        x.e->wantedMode = int(i);
        x.run(3000);
        CHECK(x.drawing && x.e->list.mode[x.e->chosen].h == 720 && x.connects == 1 && !x.disconnects && x.holds == 1 && x.releases == 1 && x.clears == cleared + 1);
        for (unsigned back = 0; back < 6; ++back) x.e->wantedMode = back & 1 ? int(i) : 0, x.run(3000);     // to and fro: macOS never sees a plug
        CHECK(x.drawing && x.connects == 1 && x.holds == 7 && x.releases == 7);
        x.e->wantedMode = int(x.e->chosen), x.run(200);
        CHECK(x.drawing && x.holds == 7 && x.releases == 8);
        x.m.tick = [&] {x.m.underrunning = x.m.r[kMdp + Scan::kIntf + 0x60] & 1;};      // the asked mode does not work: unplugged, plugged with one that does
        x.e->wantedMode = 0, x.run(15000);
        CHECK(x.drawing && x.connects == 2 && x.disconnects == 1 && x.e->chosen && x.says("mode 0 does not work"));
        x.m.tick = nullptr;
        x.pull(), x.run(1000), x.same();
    }
    {   // the boot arguments: 1080p first; no two-pixel path; the controller's own picture
        Machine x(2, 1080);
        x.report(3, true), x.run(8000);
        CHECK(x.drawing && x.sizes.back().first == 1920);
        Machine y(2, 0, true, 3000);
        y.report(3, true), y.run(12000);
        CHECK(y.drawing && y.sizes.back().first == 1920 && y.says("own test picture"));
    }
    {   // macOS does not take the display
        Machine x;
        x.refuse = true;
        x.report(3, true), x.run(8000);
        CHECK(x.e->state == Engine::kShowing && !x.connects);
        x.pull(), x.run(1000), x.same();
    }
}

// Pulled at every moment of the way up, by the cable or by the monitor's line alone.
// Plugged in again after a pull, with a link that works only slower: the controller's link part is reset under its clock before the second
// training and not before the first; the transmitters and the clock roots are as after power-on before the PHY's power goes, every time; the
// orientation goes into the combo PHY while its block is in reset and the power-down bit after that; the monitor is woken with its other bits kept.
static void pluggedAgain()
{
    Machine x;
    Model &m = x.m;
    unsigned resets = 0, resetsWithoutClock = 0, powerOffs = 0;
    bool parked = true, roots = true, typecInReset = true, powerAfterReset = true;
    const auto root = [&](uint32_t at) {return m.r[kDispCc + at + 4] & 0x700;};
    m.wrote = [&](uint64_t at, uint32_t v) {                        // before the register takes the value
        if (at == kAhb + kSwReset && (v & 1)) ++(m.running(kCcLink) ? resets : resetsWithoutClock);
        if (at == kPhy + kPhyPower && v == 2) {
            ++powerOffs;
            for (uint32_t tx : {kTxA, kTxB}) parked = parked && !m.r[kPhy + tx + kTxBias] && !m.r[kPhy + tx + kTxHighZ] && !m.r[kPhy + tx + kTxPolarity];
            parked = parked && !m.r[kPhy + kPhyConfig] && !m.r[kPhy + kResetSm] && !m.running(kCcLink) && !m.running(kCcPixel);
        }
        if (at == kDispCc + kCcLink && !(v & 1)) roots = roots && !root(kCcLinkRoot);
        if (at == kDispCc + kCcPixel && !(v & 1)) roots = roots && !root(kCcPixelRoot);
        if (at == kPhy + kComTypeC && (v & 2)) typecInReset = typecInReset && (m.r[kPhy + kComReset] & 1);
        if (at == kPhy + kComPower && (v & 1)) powerAfterReset = powerAfterReset && !(m.r[kPhy + kComReset] & 1);
    };
    m.sink.worksRate = 2;
    m.sink.dpcd[0x600] = 0x22;                                      // asleep, with a bit of its own
    x.report(3, true), x.run(9000);
    CHECK(x.drawing && x.e->link.rate == 2 && !resets && resetsWithoutClock == 1 && m.sink.dpcd[0x600] == 0x21);
    CHECK(powerOffs == 1 && parked && roots && typecInReset && powerAfterReset);
    x.pull(), x.run(1000), x.same();
    CHECK(powerOffs == 2 && parked && roots);
    x.report(3, true), x.run(9000);
    CHECK(x.drawing && x.connects == 2 && x.e->link.rate == 2 && resets == 1 && powerOffs == 3 && parked && roots && typecInReset && powerAfterReset);
    unsigned i = 0;                                                 // another mode: trained again, so reset again
    while (x.e->list.mode[i].h != 720) ++i;
    x.e->wantedMode = int(i), x.run(4000);
    CHECK(x.drawing && x.e->chosen == i && resets == 2 && parked && roots);
    m.wrote = nullptr;
    x.pull(), x.run(1000), x.same();
}

static void pulledAnywhere()
{
    uint64_t steps;
    {
        Machine x;
        x.report(3, true);
        x.m.steps = 0;
        while (!x.drawing) dp_pause(x.e->step() * 1000);
        steps = x.m.steps;
    }
    unsigned stages = 0;
    for (uint64_t at = 1; at < steps; at += at < 2000 ? 7 : steps / 400 + 1) {
        Machine x;
        x.report(stages & 1 ? 3 : 4, true, false, stages >> 1 & 1);
        x.m.steps = 0;
        bool done = false;
        x.m.tick = [&] {
            if (done || x.m.steps < at) return;
            done = true;
            x.m.sink.dead = true;
            if (stages & 4) x.report(stages & 1 ? 3 : 4, false, false, stages >> 1 & 1);
            else x.pull();
        };
        const uint64_t limit = x.m.us + 20000000;
        while (!done && x.m.us < limit) dp_pause(x.e->step() * 1000);
        CHECK(done);
        const uint64_t from = x.m.us;
        while (x.e->used && x.m.us - from < 5000000) dp_pause(x.e->step() * 1000);
        CHECK(x.m.us - from < 2500000);                             // no long wait for a monitor that has left
        x.run(500);
        x.same();
        ++stages;
    }
    printf("pulled at %u moments\n", stages);
}

// ---- sound -----------------------------------------------------------------------------------------------------------------------------

using Bytes = std::vector<uint8_t>;
static Bytes soundEdid(uint8_t flags, std::vector<Bytes> blocks, uint8_t revision = 3)      // data blocks of the CTA extension: header byte and content
{
    Bytes e = monitorEdid(vic(97), {});
    memset(&e[128], 0, 128);
    unsigned at = 132;
    for (const Bytes &b : blocks) for (uint8_t v : b) e[at++] = v;
    e[128] = 2, e[129] = revision, e[130] = uint8_t(at - 128), e[131] = flags;
    sum(&e[128]);
    return e;
}
static void soundEdidTests()
{
    SoundOffer o;
    const auto reads = [&](const Bytes &e) {readSound(e.data(), unsigned(e.size()), o); return o.enough();};
    const Bytes vics = {0x42, 97, 16}, speakers = {0x83, 1, 0, 0};
    CHECK(!reads(monitorEdid(vic(16), {16, 4})) && o.blocks == 1 && !o.descriptors);        // CTA block without a word about sound
    CHECK(reads(soundEdid(0x40, {vics})) && o.basic && !o.pcm);
    CHECK(reads(soundEdid(0x00, {{0x23, 0x09, 0x04, 0x01}})) && !o.basic && o.pcm && o.channels == 2 && o.rates == 4 && o.sizes == 1);
    CHECK(reads(soundEdid(0x40, {vics, {0x29, 0x0f, 0x7f, 0x07, 0x15, 0x07, 0x50, 0x09, 0x1f, 0x07}, speakers})) && o.descriptors == 3 && o.channels == 8 && o.rates == 0x7f);
    CHECK(!reads(soundEdid(0, {{0x23, 0x09, 0x03, 0x01}})) && o.descriptors == 1);           // no 48 kHz
    CHECK(!reads(soundEdid(0, {{0x23, 0x09, 0x04, 0x06}})));                                 // no 16 bits
    CHECK(!reads(soundEdid(0, {{0x23, 0x08, 0x04, 0x01}})));                                 // one channel
    CHECK(!reads(soundEdid(0, {{0x23, 0x15, 0x04, 0x01}})));                                 // AC-3 only
    CHECK(!reads(soundEdid(0, {{0x22, 0x09, 0x04}, vics})));                                 // cut off
    CHECK(reads(soundEdid(0x40, {}, 2)) && !reads(soundEdid(0x40, {}, 1)));                  // the first revision has other flags
    CHECK(!reads(soundEdid(0, {{0x23, 0x09, 0x04, 0x01}}, 2)));                              // and no data blocks before the third
    Bytes e = soundEdid(0x40, {});
    e[255] ^= 1;
    CHECK(!reads(e) && !o.blocks);
    readSound(e.data(), 0, o), CHECK(!o.enough());
    readSound(e.data(), 128, o), CHECK(!o.enough());
    e = soundEdid(0x40, {});
    e.resize(384), memcpy(&e[256], &e[128], 128), e[128] = 0x70, sum(&e[128]);               // behind a DisplayID block
    CHECK(reads(e) && o.blocks == 1);
    uint32_t seed = 7;
    for (int round = 0; round < 40000; ++round) {
        Bytes g(256);
        for (uint8_t &v : g) seed = seed * 1103515245 + 12345, v = uint8_t(seed >> 20);
        g[128] = 2, sum(&g[128]);
        (void)reads(g);
    }
    ModeList l = {};
    const auto named = [&](const char *name) {snprintf(l.name, sizeof l.name, "%s", name); return std::string(soundName(l));};
    CHECK(named("Mi 27 NU") == "Mi 27 NU" && named("") == "DisplayPort" && named("--") == "DisplayPort" && named("XXXX") == "DisplayPort" && named("2700") == "DisplayPort" && named("U2") == "U2");
}

struct Player {                                                     // the sound driver and the DSP
    Machine &x;
    bool up = false, there = false, deaf = false, absent = false;
    unsigned opens = 0, closes = 0, leaves = 0, late = 0, closeMs = 40;
    std::string name;
    std::vector<std::pair<uint32_t, uint32_t>> words;               // written to the engine's registers, in order

    explicit Player(Machine &machine, unsigned level = 2) : x(machine)
    {
        x.m.sink.edid = soundEdid(0x40, {{0x42, 97, 4}, {0x23, 0x09, 0x04, 0x01}});
        x.e->sound.level = level;
        x.e->sound.sink = {this,
                           [](void *c, const ModeList &l) {
                               Player *p = static_cast<Player *>(c);
                               CHECK(p->engine() && !p->up);
                               ++p->opens, p->name = soundName(l);
                               return p->up = p->there = !p->absent;
                           },
                           [](void *c, bool leaves, uint32_t ms) {
                               Player *p = static_cast<Player *>(c);
                               CHECK(p->up ? p->engine() && ms >= 500 : leaves);
                               ++p->closes, p->leaves += leaves;
                               if (leaves) p->there = false;
                               if (!p->up) return true;
                               dp_pause((p->deaf ? ms : p->closeMs) * 1000);
                               p->late += p->deaf;
                               p->up = false;
                               return !p->deaf;
                           }};
        x.m.wrote = [this](uint64_t at, uint32_t v) {
            const uint32_t o = uint32_t(at - kLink);
            const bool ours = o == 0x44 || (o >= 0x200 && o < 0x300);
            if (at >= kLink && at < kLink + 0x400 && ours) {
                words.push_back({o, v});
                if (o == 0x200 && !(v & 1)) CHECK(!up);             // never under the DSP's feet
                return;
            }
            // While the engine runs nobody changes the link, the mode, a clock or the PHY.
            const bool link = (at >= kLink && at < kPixel + 0x400) || (at >= kDispCc && at < kDispCc + 0xa000) || (at >= kPhy && at < kPhy + 0x4000) || at == kMdp + Scan::kIntf;
            if (link) CHECK(!engine() && !up);
        };
    }
    bool engine() {return x.m.r[kLink + 0x200] & 1;}
    bool untouched()                                                // every word as the model began
    {
        for (uint32_t at = 0x200; at < 0x300; at += 4) if (x.m.r[kLink + at] != (at == 0x228 ? 0x1000u : at == 0x22c ? 0xfu : at == 0x200 ? 0x10u : 0)) return false;
        return x.m.r[kLink + 0x44] == 0x1003f;
    }
    void before()
    {
        x.m.r[kLink + 0x228] = 0x1000, x.m.r[kLink + 0x22c] = 0xf, x.m.r[kLink + 0x200] = 0x10, x.m.r[kLink + 0x44] = 0x1003f;
    }
};

static void soundTests()
{
    soundEdidTests();
    {   // off: not one word, whatever the monitor offers
        Machine x;
        Player p(x, 0);
        p.before();
        x.report(3, true), x.run(8000);
        CHECK(x.drawing && !p.opens && !p.closes && p.words.empty() && p.untouched() && !x.says("DpAudio"));
        x.pull(), x.run(1000), x.same();
        CHECK(p.words.empty() && !p.closes && !x.says("DpAudio"));
    }
    {   // looks only
        Machine x;
        Player p(x, 1);
        p.before();
        x.report(3, true), x.run(8000);
        CHECK(x.drawing && !p.opens && p.words.empty() && p.untouched());
        CHECK(x.says("DpAudio: capability: 1 CTA blocks, basic audio yes, 1 descriptors, stereo PCM at 48 kHz described") && x.says("would write 228: 00101066 (is 00001000)") &&
              x.says("would write 210: 80004130") && x.says("nothing is written"));
        x.pull(), x.run(1000), x.same();
        CHECK(p.words.empty() && !p.closes);
    }
    {   // a monitor without sound
        Machine x;
        Player p(x);
        x.m.sink.edid = monitorEdid(vic(97), {16});
        x.report(3, true), x.run(8000);
        CHECK(x.drawing && !p.opens && p.words.empty() && x.says("this monitor has no sound for us"));
        x.m.sink.edid.clear();
        x.pull(), x.run(1000), x.report(3, true), x.run(9000);
        CHECK(x.drawing && !p.opens && p.words.empty());
    }
    {   // the words and their order, from UniXNU-iceland; then off, everything as before, and once more with the next plug
        Machine x;
        Player p(x);
        p.before();
        x.report(3, true), x.run(8000);
        const std::vector<std::pair<uint32_t, uint32_t>> on = {
            {0x228, 0x00101066}, {0x22c, 0x0000000c}, {0x240, 0xce020000}, {0x244, 0x67010000}, {0x230, 0x67010000}, {0x234, 0x33443517}, {0x2a8, 0x84840000}, {0x2ac, 0x3344d71b},
            {0x278, 0xd8050000}, {0x27c, 0x00004b0f}, {0x290, 0x71060000}, {0x294, 0x00004b0f}, {0x210, 0x80004130}, {0x044, 0x00000025}, {0x200, 0x11}};
        CHECK(x.drawing && p.up && p.opens == 1 && p.engine() && p.words == on && p.name == "TEST 1");
        CHECK(!x.says("read otherwise 1") && x.says("engine on: HBR3, 4 lanes, 14 words set, 0 read otherwise"));
        x.run(20000);
        CHECK(p.up && p.opens == 1 && p.words == on && x.says("DpAudio: engine: config 00000011"));
        x.pull(), x.run(1000), x.same();
        CHECK(!p.up && !p.there && p.closes == 1 && p.leaves == 1 && p.untouched() && x.says("words put back"));
        p.words.clear();
        x.report(3, true), x.run(8000);
        CHECK(p.up && p.opens == 2 && p.words == on);
        x.pull(), x.run(1000), x.same();
        CHECK(p.untouched());
    }
    {   // every rate and width of the link; a packet somebody else has set up stays
        const uint32_t clock[4] = {0x80004100, 0x80004110, 0x80004120, 0x80004130}, levels[5] = {0, 14, 8, 0, 5};
        for (unsigned rate = 0; rate < 4; ++rate)
            for (unsigned lanes : {1u, 2u, 4u}) {
                Machine x;
                Player p(x);
                x.m.sink.worksRate = rate, x.m.sink.worksLanes = lanes, x.m.sink.edid[54 + 0] = 0;
                Mode small = vic(4);
                detailed(&x.m.sink.edid[54], small), sum(&x.m.sink.edid[0]);
                x.m.r[kLink + 0x294] = 0x00120000;
                x.report(3, true), x.run(12000);
                CHECK(x.drawing && p.up && x.e->link.rate == rate && x.e->link.lanes == lanes);
                CHECK(x.m.r[kLink + 0x210] == clock[rate] && x.m.r[kLink + 0x44] == levels[lanes] && x.m.r[kLink + 0x228] == 0x100026 && !x.m.r[kLink + 0x290] && x.m.r[kLink + 0x294] == 0x120000);
                x.pull(), x.run(1000), x.same();
            }
    }
    {   // another mode, and the same one again after a fault: off before, on after, the monitor stays known
        Machine x;
        Player p(x);
        p.before();
        x.report(3, true), x.run(8000);
        unsigned i = 0;
        while (x.e->list.mode[i].h != 720) ++i;
        for (unsigned round = 1; round < 6; ++round) {
            p.words.clear();
            x.e->wantedMode = round & 1 ? int(i) : 0, x.run(3000);
            CHECK(x.drawing && x.connects == 1 && p.up && p.there && p.opens == round + 1 && p.closes == round && !p.leaves && p.engine());
        }
        x.m.sink.dpcd[0x202] = 0, x.m.sink.dpcd[0x204] = 0;
        x.report(3, true, true), x.run(9000);
        CHECK(x.drawing && p.up && p.there && p.opens == 7 && !p.leaves);
        x.m.tick = [&] {x.m.underrunning = x.m.r[kMdp + Scan::kIntf + 0x60] & 1;};           // the asked mode does not work: macOS sees a plug
        x.e->wantedMode = 0, x.run(15000);
        CHECK(x.drawing && x.connects == 2 && p.up && p.opens == 8 && p.leaves == 1);
        x.m.tick = nullptr;
        x.pull(), x.run(1000), x.same();
        CHECK(!p.up && !p.there && p.untouched());
    }
    {   // the DSP does not answer: the picture waits a second and goes on
        Machine x;
        Player p(x);
        p.before(), p.deaf = true;
        x.report(3, true), x.run(8000);
        unsigned i = 0;
        while (x.e->list.mode[i].h != 720) ++i;
        x.e->wantedMode = int(i), x.run(4000);
        CHECK(x.drawing && p.opens == 2 && p.late == 1 && x.says("the stream is not closed after 1000 ms"));
        x.pull(), x.run(1500), x.same();
        CHECK(p.late == 2 && p.untouched());
    }
    {   // no sound driver: the engine does not stay on
        Machine x;
        Player p(x);
        p.before(), p.absent = true;
        x.report(3, true), x.run(8000);
        CHECK(x.drawing && p.opens == 1 && !p.engine() && p.untouched() && x.says("no sound driver takes the monitor"));
        x.pull(), x.run(1000), x.same();
        CHECK(!p.closes);
    }
    {   // the adapter loses its monitor
        Machine x;
        Player p(x);
        x.m.sink.dpcd[5] = 0x11, x.m.sink.dpcd[0x80] = 3, x.m.sink.dpcd[0x81] = 120, x.m.sink.dpcd[0x200] = 1;
        x.report(3, true), x.run(9000);
        CHECK(x.drawing && p.up);
        x.m.sink.dpcd[0x200] = 0;
        x.report(3, true, true), x.run(1500);
        CHECK(!x.drawing && !p.up && !p.there && x.e->state == Engine::kNoMonitor);
        x.m.sink.dpcd[0x200] = 1;
        x.report(3, true, true), x.run(9000);
        CHECK(x.drawing && p.up && p.opens == 2);
        x.pull(), x.run(1000), x.same();
    }
    // Pulled at any moment while it plays and while the mode changes, with a DSP that answers and one that does not.
    unsigned pulls = 0;
    for (uint64_t at = 0; at < 3000; at += at < 400 ? 3 : 41) {
        Machine x;
        Player p(x);
        p.before(), p.deaf = pulls & 1, p.closeMs = 40 + pulls % 90;
        x.report(3, true), x.run(5000);
        CHECK(p.up);
        unsigned i = 0;
        while (x.e->list.mode[i].h != 720) ++i;
        x.e->wantedMode = int(i);
        x.m.steps = 0;
        bool done = false;
        x.m.tick = [&] {
            if (done || x.m.steps < at) return;
            done = true, x.m.sink.dead = true;
            if (pulls & 2) x.report(3, false);
            else x.pull();
        };
        while (!done) dp_pause(x.e->step() * 1000);
        const uint64_t from = x.m.us;
        while (x.e->used && x.m.us - from < 5000000) dp_pause(x.e->step() * 1000);
        CHECK(x.m.us - from < 3500000);
        x.run(500), x.same();
        CHECK(!p.up && !p.there && p.untouched());
        ++pulls;
    }
    printf("sound: all passed, pulled at %u moments\n", pulls);
}

// baldur-dp-direct: the stream moves to a bank of its own at the first mode (bank 2 is the touch driver's too) and keeps it; the address and stride
// registers; the latch rule on the model's pipe, which names a new address only from the next frame on; a bank nobody shares is set up in place;
// refusals leave the SMMU alone and say why.
static void directTests()
{
    {
        Machine x;
        x.m.direct = true;
        x.e->tablePa = 0x123456000ull;
        x.report(3, true);
        x.run(8000);
        CHECK(x.drawing && x.e->translation.active() && x.e->tablePa && x.e->translation.bank == 77 && x.e->translation.home == 2);
        CHECK(x.says("SMMU: entry 0 shares the display's bank 2: the stream gets bank 77 of its own"));
        CHECK(x.says("SMMU: the display's stream translates: entry 2 80020800 -> bank 77 (its own; bank 2 is shared with others and stays as found), control 00000127, table 0x123456000, ASID "));
        const uint64_t kBank = kOwnBank, cba2r = 0x15001800 + 4 * 77;
        const uint32_t asid = x.m.r[kBank + 0x24] >> 16;
        CHECK(x.m.r[kBank + 0x20] == 0x23456000 && (x.m.r[kBank + 0x24] & 0xffff) == 1 && asid != 0 && asid != 5 && asid != 9);   // not the USB's or the sensors' number
        CHECK(x.m.r[kBank + 0x30] == Translation::kTcr && x.m.r[kBank + 0x10] == (2u | 7u << 15) && x.m.r[kBank + 0x38] == 0x44 && x.m.r[kBank + 0x3c] == 0);
        CHECK(x.m.r[kBank] == kControlRead && x.m.r[cba2r] == 1 && x.m.r[kBank + 0x28] == 0 && x.m.r[kBank + 0x2c] == 0 && x.m.r[kBank + 0x58] == kFormat);
        CHECK(x.m.r[0x15001000 + 4 * 77] == 0x1f000 && x.m.r[0x15000c08] == 77 && x.m.routeWrites == 1);                 // the bank's attributes as bank 2's; the route moved
        CHECK(x.m.tlbInvalidations == 1 && x.m.tlbSyncs == 1 && x.m.tlbAsid == asid && x.m.globalInvalidations == 1 && x.m.globalSyncs == 1);
        CHECK(x.m.r[bankAt(2)] == 0xe0 && x.m.r[0x15000c00] == 2 && x.m.r[0x15000c04] == 2 && x.m.r[0x15000808] == 0x80020800 && x.m.r[0x15001008] == 0x1f000);   // bank 2 and the others as found
        CHECK(x.m.r[bankAt(78)] == 0x27 && x.m.r[0x15000c00 + 4 * 119] == 78 && x.m.r[bankAt(40)] == 0x27);
        Scan &s = x.e->scan;
        const uint64_t rec0 = kMdp + s.dmaAt(s.dma[0]) + 0x1000, rec1 = kMdp + s.dmaAt(s.dma[1]) + 0x1000;
        CHECK(s.halves == 2 && s.width == 3840 && s.height == 2160 && x.m.r[rec0 + 0x5c] == 3840 * 4 && x.m.r[rec0 + 0x4c] == 0xbe000000);
        CHECK(s.reading(0) == 0xbe000000 && s.reading(1) == 0xbe000000 + 1920 * 4);
        const uint32_t f0 = s.frames();                             // a direct picture: window 1, offset 0x4000, the surface's own stride
        s.show(0x44004000, 15424);
        CHECK(x.m.r[rec0 + 0x4c] == 0x44004000 && x.m.r[rec0 + 0x5c] == 15424 && x.m.r[rec1 + 0x4c] == 0x44004000 + 1920 * 4 && x.m.r[rec1 + 0x5c] == 15424);
        baldur_dp_direct::Latch l = {};
        l.flushed(f0, 0x44004000);
        CHECK(s.shown() && s.reading(0) == 0xbe000000 && !l.done(s.frames(), s.shown(), s.reading(0)));
        x.run(20);
        CHECK(s.frames() > f0 && s.reading(0) == 0x44004000 && l.done(s.frames(), s.shown(), s.reading(0)) && l.named);
        s.show(0xc0000000, 3840 * 4);                               // the copy path again: its stride is back
        CHECK(x.m.r[rec0 + 0x5c] == 3840 * 4 && x.m.r[rec0 + 0x4c] == 0xc0000000 && x.m.r[rec1 + 0x4c] == 0xc0000000 + 1920 * 4);
        uint32_t e2 = 1;
        CHECK(s.errors(0, &e2) == 0 && e2 == 0);
        x.m.r[kBank + 0x58] = kFormat | 0x2;                        // a refused access: told, counted, cleared
        x.m.r[kBank + 0x60] = 0x4c000000;
        x.m.r[kBank + 0x68] = 0x11;
        x.run(1500);
        CHECK(x.e->faults == 1 && x.says("the SMMU refused the display's access to 0x4c000000 (fault 00000402, syndrome 00000011") && x.m.r[kBank + 0x58] == kFormat);
        x.e->translation.invalidate();
        CHECK(x.m.tlbInvalidations == 2 && x.m.tlbSyncs == 2);
        x.pull();
        x.run(1000);
        x.same();                                                   // the controller's registers are back; the SMMU keeps translating
        CHECK((x.m.r[kBank] & 1) && x.e->translation.active());
        x.report(3, true);
        x.run(8000);
        CHECK(x.drawing && x.m.tlbInvalidations == 2 && x.m.globalInvalidations == 1 && x.m.routeWrites == 1 && x.e->tablePa);    // not set up twice
        x.pull();
        x.run(1000);
        x.same();
    }
    {                                                               // nobody shares bank 2: the stream still gets a bank of its own, bank 2 untouched
        Machine x;
        x.m.direct = true;
        for (const uint64_t at : {0x15000800ull, 0x15000804ull, 0x15000c00ull, 0x15000c04ull}) x.m.r.erase(at);
        x.e->tablePa = 0x123456000ull;
        x.report(3, true);
        x.run(8000);
        CHECK(x.drawing && x.e->translation.active() && x.e->translation.bank == 77);
        CHECK(x.says("SMMU: the display's stream translates: entry 2 80020800 -> bank 77 (its own; bank 2 was the boot loader's and stays as found), control 00000127, table 0x123456000, ASID ") && !x.says("shares"));
        CHECK(x.m.r[kBank] == 0xe0 && x.m.r[kOwnBank] == kControlRead && x.m.r[kOwnBank + 0x20] == 0x23456000 && x.m.r[0x15001800 + 4 * 77] == 1 && x.m.r[0x15000c08] == 77);
        CHECK(x.m.tlbInvalidations == 1 && x.m.globalInvalidations == 1 && x.m.globalSyncs == 1 && x.m.routeWrites == 1);
        x.pull();
        x.run(1000);
        x.same();
    }
    {                                                               // the SMMU does not finish dropping the old route: the bank stays on and routed, direct is refused
        Machine x;
        x.m.direct = true;
        x.m.r[0x15000074] = 1;
        x.e->tablePa = 0x123456000ull;
        x.report(3, true);
        x.run(8000);
        CHECK(x.drawing && !x.e->translation.active() && !x.e->tablePa && x.says("the display's stream does not translate (the SMMU did not finish dropping the old route): every picture is copied"));
        CHECK(x.says("stays on with our table") && x.m.r[kOwnBank] == kControlRead && x.m.r[0x15000c08] == 77 && x.m.r[kBank] == 0xe0 && x.m.routeWrites == 1);
        x.m.r[0x15000074] = 0;                                      // even with the SMMU answering now, nothing is tried again
        CHECK(!x.e->translation.enable(0x123456000ull) && !strcmp(x.e->translation.why, "the stream's route is in doubt from an earlier try") && x.m.routeWrites == 1);
    }
    {                                                               // the entry changes between look() and the route write: the bank goes off again, nothing routed
        Machine x;
        x.m.direct = true;
        x.m.beforeRoute = [&x] {x.m.r[0x15000c08] = 1u << 16 | 2;};   // a bypass route appears while the bank is set up
        x.e->tablePa = 0x123456000ull;
        x.report(3, true);
        x.run(8000);
        CHECK(x.drawing && !x.e->translation.active() && !x.e->tablePa && x.says("the display's stream does not translate (the stream's entry changed meanwhile)"));
        CHECK(x.m.routeWrites == 0 && x.m.globalInvalidations == 0 && !(x.m.r[kOwnBank] & 1) && x.m.r[0x15000c08] == (1u << 16 | 2));
    }
    static const char *const kWhy[] = {"the stream's bank is not stage 1 with translation off and no fault", "more than one entry covers the stream", "the stream is not routed to a bank",
                                       "the stream's bank is not stage 1 with translation off and no fault", "no bank is idle", "the stream's entry covers other streams too"};
    for (unsigned bad = 0; bad < 6; ++bad) {                        // translating already; two entries; a bypass route; a stage-2 bank; no idle bank; a wide mask: refused, nothing written, the reason said
        Machine x;
        x.m.direct = true;
        x.e->tablePa = 0x123456000ull;
        if (bad == 0) x.m.r[kBank] |= 1;
        if (bad == 1) x.m.r[0x15000800 + 4 * 7] = 0x80000800, x.m.r[0x15000c00 + 4 * 7] = 9;
        if (bad == 2) x.m.r[0x15000c08] = 1u << 16 | 2;
        if (bad == 3) x.m.r[0x15001008] = 0;
        if (bad == 4) for (unsigned b = 1; b < 79; ++b) if (b != 2) x.m.r[bankAt(b)] |= 1;     // every bank but the shared one translates for somebody
        if (bad == 5) x.m.r[0x15000808] = 0x80060800;
        const auto before = x.m.r;
        x.report(3, true);
        x.run(8000);
        CHECK(x.drawing && !x.e->translation.active() && !x.e->tablePa && x.says("every picture is copied"));
        CHECK(x.e->translation.why && !strcmp(x.e->translation.why, kWhy[bad]));
        CHECK(x.says((std::string("the display's stream does not translate (") + kWhy[bad] + "): every picture is copied").c_str()));
        for (auto &[at, v] : x.m.r)
            if (at >= 0x15000000 && at < 0x15100000) CHECK((before.count(at) ? before.at(at) : 0) == v);
        x.pull();
        x.run(1000);
        x.same();
    }
    {                                                               // no table: nothing about the SMMU (the model stops on a write)
        Machine x;
        x.report(3, true);
        x.run(8000);
        CHECK(x.drawing && !x.e->translation.active() && !x.says("SMMU"));
        x.pull();
        x.run(1000);
        x.same();
    }
}

int main(int count, char **)
{
    verbose = count > 1;
    edidTests();
    fastModes();
    numberTests();
    plugTests();
    goodDay();
    directTests();
    badDays();
    pluggedAgain();
    pulledAnywhere();
    soundTests();
    printf("all tests passed\n");
}

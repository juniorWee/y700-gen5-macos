// SPDX-License-Identifier: BSD-2-Clause-Patent
// The driver against a model of the hardware: registers with clocks that must run, an I2C switch on two pins, a PHY that locks when it is set up,
// a monitor behind the AUX channel that trains only with the right levels and patterns, a display controller that counts frames. The model stops
// the test when a block without clock is touched, as the tablet would.
#define BALDUR_DP_MODEL 1
#include "../BaldurDpEngine.h"
#include <assert.h>
#include <functional>
#include <map>
#include <set>
#include <stdarg.h>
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
    unsigned worksRate = 3, worksLanes = 4, needVoltage = 2, needEmphasis = 1, defers = 1, segment = 0, offset = 0;
    bool never = false, dead = false, clockNever = false;
};

struct Model {
    std::map<uint64_t, uint32_t> r;
    uint64_t us = 0, steps = 0, frameStart = 0;
    uint32_t aux = 0, auxTicks = 0;
    std::vector<uint8_t> out, in;
    size_t inAt = 0;
    bool reading = false, underrunning = false, frozen = false, translated = false, busyIntf = false;
    Sink sink;
    std::function<void()> tick;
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
        r[0x15000020] = 0x02;
        r[0x15000024] = 0x20000000;
        r[0x15000800] = 0x80000800;
        r[0x15000c00] = 0x00000001;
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
        const bool eq = cr && lanes <= sink.worksLanes && (set >> 3 & 3) >= sink.needEmphasis &&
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
        return r[at];
    }
    void store(uint64_t at, uint32_t v)
    {
        clocked(at);
        // The panel's blocks are only read.
        if (at >= kMdp && at < kMdp + kMdpBytes) {
            const uint32_t o = uint32_t(at - kMdp);
            const bool panel = (o >= 0x1f000 && o < 0x20000) || (o >= 0x103000 && o < 0x123000) || (o >= 0x97000 && o < 0xa0000) || (o >= 0x2b000 && o < 0x4f000) ||
                               (o >= 0x18e000) || (o >= 0x163000 && o < 0x165000);
            if (panel) stopped("the panel's register is written", at);
            if (o == Scan::kStatusClear) {CHECK(v == 1u << 24); return;}
        }
        if (at >= 0x15000000 && at < 0x15100000) stopped("SMMU written", at);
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
uint32_t ld32(uintptr_t at) {return model->load(at);}
void st32(uintptr_t at, uint32_t v) {model->store(at, v);}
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
        CHECK(!drawing && connects == disconnects);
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

int main(int count, char **)
{
    verbose = count > 1;
    edidTests();
    numberTests();
    plugTests();
    goodDay();
    badDays();
    pulledAnywhere();
    printf("all tests passed\n");
}

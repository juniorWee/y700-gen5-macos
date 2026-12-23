// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// From the sensor's wires to memory: clock controller, CSIPHY, CSID 0 and the raw write master of TFE 0. No image processor and no
// firmware takes part: the sensor's 10 bit pixels arrive in memory as they come over the wires.
// Sequences: UniXNU-iceland (package/camera/IcelandCameraStream.h), which streams this way on the same chip; compared with Linux (camss,
// camcc-kaanapali, phy-qcom-mipi-csi2) on this tablet, where both cameras work. PHY, clocks of the PHY and link rates are this board's.
//
// Order matters. A register of the camera answers only with its power domain and clocks on, and without the bus vote (MM1) switching the
// domain on hangs the machine. So everything here is remembered in up_ and undone in the opposite order, whatever the step that failed.
#include "BaldurCameraPower.h"

namespace {

struct Source {const char *name; uint32_t at, value;};                      // a clock's source and divider
struct Branch {const char *name; uint32_t at; bool waited;};                // waited: its "off" flag must clear

// Linux keeps these on for good.
constexpr uint32_t kAlwaysOn[] = {0x21398, 0x21390, 0x21364, 0x21368};
constexpr uint32_t kTitanTop = 0x21334, kTfe0 = 0x21004;                    // power switches
constexpr Source kSources[] = {
    {"cphy_rx 400 MHz", 0x21064, 0x105}, {"csid 400 MHz", 0x212a4, 0x105}, {"phy timer 400 MHz", 0, 0x301},    // the timer's place is the board's
    {"tfe_0 360 MHz", 0x21018, 0x601}, {"camnoc_rt_axi 300 MHz", 0x212cc, 0x100203},
};
constexpr Branch kBranches[] = {
    {"cam_top_ahb", 0x2137c, true}, {"cam_top_fast_ahb", 0x2136c, true}, {"core_ahb", 0x21348, false}, {"camnoc_rt_axi", 0x212e4, true},
    {"camnoc_nrt_axi", 0x212f8, false}, {"qdss_debug_xo", 0x21330, true}, {"tfe_0_main_fast_ahb", 0x2105c, true}, {"tfe_0_main", 0x21030, true},
    {"camnoc_rt_tfe_0_main", 0x21040, true}, {"camnoc_rt_tfe_1_main", 0x210bc, false}, {"camnoc_rt_tfe_2_main", 0x21120, false},
    {"csid", 0x212bc, true}, {"csid_csiphy_rx", 0x20020, true}, {"csiphy", 0, true}, {"phy timer", 0, true},   // the last two are the board's
};
constexpr unsigned kSourceCount = sizeof kSources / sizeof kSources[0], kBranchCount = sizeof kBranches / sizeof kBranches[0];

struct LaneStep {uint16_t at; uint8_t value, waitUs;};
constexpr uint8_t kSettleAt = 0x08;
constexpr LaneStep kDataLane[] = {
    {0x94, 0x00, 0}, {0xa0, 0x00, 0}, {0x90, 0x0f, 0}, {0x98, 0x08, 0}, {0x94, 0x07, 1}, {0x30, 0x00, 0}, {0x00, 0x8e, 0}, {0x38, 0xfe, 0}, {0x2c, 0x01, 0},
    {0x34, 0x0f, 0}, {0x1c, 0x0a, 0}, {0x14, 0x60, 0}, {0x3c, 0xb8, 0}, {0x04, 0x0c, 0}, {0x20, 0x00, 0}, {kSettleAt, 0, 0}, {0x10, 0x52, 0},
};
constexpr LaneStep kClockLane[] = {
    {0x94, 0x00, 0}, {0xa0, 0x00, 0}, {0x90, 0x0f, 0}, {0x98, 0x08, 0}, {0x94, 0x07, 1}, {0x30, 0x00, 0}, {0x28, 0x04, 0}, {0x00, 0x80, 0}, {0x0c, 0xff, 0},
    {0x38, 0x1f, 0}, {0x2c, 0x01, 0}, {0x34, 0x0f, 0}, {0x1c, 0x0a, 0}, {0x14, 0x60, 0}, {0x3c, 0xb8, 0}, {0x04, 0x0c, 0}, {0x20, 0x00, 0},
    {kSettleAt, 0, 0}, {0x10, 0x52, 0},
};
constexpr uint32_t kClockLaneAt = 0xe00;
constexpr uint32_t kLaneAt[] = {0x000, kClockLaneAt, 0x400, 0x800, 0xc00};

// How long the PHY waits before it trusts a lane's high speed state, in periods of its timer (Linux csiphy_settle_cnt_calc).
constexpr uint32_t settleCount(uint32_t linkHz, uint32_t timerHz)
{
    const uint64_t halfPeriod = 1000000000000ull / linkHz / 2;              // ps
    return uint32_t((85000 + 6 * halfPeriod) / (1000000000000ull / timerHz)) - 6;
}
static_assert(settleCount(kCameras[0].linkHz, 400000000) == 31 && settleCount(kCameras[1].linkHz, 400000000) == 29);

class Path {
    enum : uint32_t {
        UpBus = 1, UpAxi = 2, UpAlways = 4, UpTitan = 8, UpPll0 = 0x10, UpPll3 = 0x20, UpSources = 0x40, UpTfe = 0x80, UpBranches = 0x100,
        UpReceiver = 0x200, UpWriter = 0x400, UpPhy = 0x800,
    };
    enum : uint32_t {                                                       // CSID
        ResetConfig = 0x108, ResetCommand = 0x10c, IrqCommand = 0x110, RupCommand = 0x114, AupCommand = 0x118, UpdateCommand = 0x11c,
        TopStatus = 0x180, TopMask = 0x184, TopClear = 0x188, BufStatus = 0x1a0, BufMask = 0x1a4, BufClear = 0x1a8, RxStatus = 0x1b0, RxMask = 0x1b4,
        RxClear = 0x1b8, RdiStatus = 0x224, RdiMask = 0x228, RdiClear = 0x22c, RxConfig0 = 0x880, RxConfig1 = 0x884, RdiConfig0 = 0x5480,
        RdiControl = 0x5488, RdiConfig1 = 0x5494, RdiPixelStore = 0x5498, Rdi0 = 1u << 8, Rdi0Done = 1u << 16,
    };
    static constexpr uint32_t kWriter = 0x2c00;                             // VFE: write master 23, raw path 0
    enum : uint32_t {Collapse = 1u << 0, HardwareBits = 6, Retain = 1u << 11, Waits = 0xfffu << 12, WaitsWanted = 2u << 20 | 2u << 16 | 0xfu << 12};

    Window gcc_ = {}, cc_ = {}, csid_ = {}, vfe_ = {}, phy_[kBaldurCameraCount] = {};
    uint32_t up_ = 0;
    uint32_t axi_ = 0, always_[4] = {}, titan_ = 0, tfe_ = 0, sources_[kSourceCount] = {}, branches_[kBranchCount] = {};
    const Board *board_ = nullptr;
    Rails *rails_ = nullptr;
    unsigned camera_ = 0;

    uint32_t sourceAt(unsigned i) const {return kSources[i].at ? kSources[i].at : board_->timerSource;}
    uint32_t branchAt(unsigned i) const {return kBranches[i].at ? kBranches[i].at : i + 1 == kBranchCount ? board_->timerBranch : board_->phyBranch;}

    bool switchOn(const char *name, uint32_t at, uint32_t *found)
    {
        *found = cc_.get(at);
        if ((*found & Waits) != WaitsWanted || (*found & HardwareBits)) cc_.change(at, Waits | HardwareBits, WaitsWanted);
        cc_.clear(at, Collapse);
        const bool on = cc_.wait(at + 4, 1u << 16, 1u << 16, 2000, 10);
        if (on) {
            camera_pause(1);
            cc_.set(at, Retain);
        }
        if (!on || gCareful) camera_log("power switch %s: %08x (was %08x) %s", name, cc_.get(at), *found, on ? "on" : "DOES NOT COME ON");
        return on;
    }
    bool switchOff(const char *name, uint32_t at, uint32_t found) const
    {
        cc_.set(at, Collapse);
        const bool off = cc_.wait(at + 4, 1u << 15, 1u << 15, 2000, 10);
        if (!off) camera_log("power switch %s does not go off: %08x", name, cc_.get(at));
        cc_.change(at, Waits | HardwareBits | Retain, found & (Waits | HardwareBits | Retain));
        return off;
    }

    // A PLL of the "lucid" kind. Set up from reset every time: set up in standby, the OnePlus Pad 2 Pro's ran 4.9 % fast.
    bool pllOn(const char *name, uint32_t at, uint32_t multiplier, uint32_t fraction, uint32_t user) const
    {
        enum : uint32_t {Mode = 0, Operate = 4, L = 0x10, Alpha = 0x14, User = 0x18, UserHigh = 0x1c, Config = 0x20, Output = 1, NotReset = 4, Locked = 1u << 31};
        if (cc_.get(at + User) & 1u << 25) {
            camera_log("%s is switched by votes: not ours", name);
            return false;
        }
        if ((cc_.get(at + Mode) & Output) && (cc_.get(at + Operate) & 1)) {
            camera_log("%s runs already: not ours", name);
            return false;
        }
        if (cc_.get(at + Mode) & NotReset) {
            cc_.clear(at + Mode, Output | NotReset);
            camera_pause(10);
        }
        cc_.put(at + L, multiplier | 0x48u << 16);
        cc_.put(at + Alpha, fraction);
        cc_.put(at + Config, 0x25c400e7);
        cc_.put(at + Config + 4, 0x0a8062e0);
        cc_.put(at + Config + 8, 0xf51dea20);
        cc_.put(at + User, user);
        cc_.put(at + UserHigh, 2);
        cc_.clear(at + Mode, Output);
        cc_.put(at + Operate, 0);
        cc_.set(at + Mode, NotReset);
        cc_.put(at + Operate, 1);
        if (!cc_.wait(at + Mode, Locked, Locked, 1500, 10)) {
            camera_log("%s does not lock: %08x", name, cc_.get(at + Mode));
            return false;
        }
        cc_.set(at + User, 7);
        cc_.set(at + Mode, Output);
        return true;
    }
    void pllOff(uint32_t at) const
    {
        cc_.clear(at, 1);
        cc_.clear(at + 0x18, 7);
        cc_.put(at + 4, 0);
    }

    bool setSource(unsigned i, uint32_t value) const
    {
        const uint32_t at = sourceAt(i);
        cc_.set(at, 2);                                                     // runs during the change
        bool ok = cc_.wait(at, 1u << 31, 0, 500, 10);
        if (ok) {
            cc_.put(at + 4, value);
            cc_.set(at, 1);
            ok = cc_.wait(at, 1, 0, 500, 10);
        }
        cc_.clear(at, 2);
        if (!ok) camera_log("clock source %s does not change: %08x %08x", kSources[i].name, cc_.get(at), cc_.get(at + 4));
        return ok;
    }

public:
    bool isUp() const {return up_ != 0;}

    // Steps 1 to 9. stop: end after that step (0: none), for the first tests.
    bool on(unsigned camera, Rails &rails, bool wideBus, unsigned stop)
    {
        camera_ = camera;
        board_ = &kCameras[camera];
        auto ends = [stop](unsigned step) {
            if (stop != step) return false;
            camera_log("baldur-camera-stop=%u: ends here", step);
            return true;
        };
        if (!gcc_.open(kGccPa, kGccBytes) || !cc_.open(kCamccPa, 0x30000) || !csid_.open(kCsidPa, 0x6000) || !vfe_.open(kVfePa, 0x4000) ||
            !phy_[camera].open(board_->phyPa, 0x2000)) return false;

        next("1 supplies of the PHY, levels, bus");
        if (board_->phy09 == &kPhy09Rear && !rails.on(kPhy09Rear)) return false;
        if (!rails.forPhy(kPhy12) || !rails.forPhy(*board_->phy09)) return false;
        rails_ = &rails;
        up_ |= UpBus;
        if (!rails.votes.multimedia(true)) return false;
        if (wideBus && (!rails.votes.bus("MM0", 0x400, 0x400) || !rails.votes.bus("SH1", 0, 1))) return false;
        if (ends(1)) return false;

        next("2 the camera's clocks in GCC");
        if (gcc_.get(kGccAhb) >> 31) {
            camera_log("GCC gives the camera no register clock (%08x)", gcc_.get(kGccAhb));
            return false;
        }
        axi_ = gcc_.get(kGccHfAxi);
        up_ |= UpAxi;
        gcc_.set(kGccHfAxi, 1);
        camera_detail("GCC: ahb %08x, hf axi %08x (was %08x), sf axi %08x", gcc_.get(kGccAhb), gcc_.get(kGccHfAxi), axi_, gcc_.get(kGccSfAxi));
        if (ends(2)) return false;

        next("3 the camera's clock controller, first read");
        const uint32_t titan = cc_.get(kTitanTop);
        camera_detail("clock controller: switches %08x %08x, PLL0 %08x, PLL3 %08x", titan, cc_.get(kTfe0), cc_.get(0), cc_.get(0x3000));
        if (titan == 0xffffffffu || titan >> 31) {
            camera_log("the camera's power domain is on already: somebody else's");
            up_ = 0;                                                        // it lives on this bus and this clock: neither is given back
            return false;
        }
        up_ |= UpAlways;
        for (unsigned i = 0; i < 4; ++i) {
            always_[i] = cc_.get(kAlwaysOn[i]);
            if (!(always_[i] & 1)) cc_.set(kAlwaysOn[i], 1);
        }
        if (ends(3)) return false;

        next("4 power switch TITAN_TOP");
        up_ |= UpTitan;
        if (!switchOn("TITAN_TOP", kTitanTop, &titan_) || ends(4)) return false;

        next("5 PLL 0 and 3");
        up_ |= UpPll0;
        if (!pllOn("PLL0", 0x0000, 0x3e, 0x8000, 0x8408)) return false;     // 1200 MHz
        up_ |= UpPll3;
        if (!pllOn("PLL3", 0x3000, 0x25, 0x8777, 0x0408)) return false;     // 720.6 MHz
        camera_detail("PLL0 %08x and PLL3 %08x locked", cc_.get(0), cc_.get(0x3000));
        if (ends(5)) return false;

        next("6 clock sources");
        for (unsigned i = 0; i < kSourceCount; ++i) sources_[i] = cc_.get(sourceAt(i) + 4);
        up_ |= UpSources;
        for (unsigned i = 0; i < kSourceCount; ++i) if (!setSource(i, kSources[i].value)) return false;
        if (ends(6)) return false;

        next("7 power switch TFE_0");
        up_ |= UpTfe;
        if (!switchOn("TFE_0", kTfe0, &tfe_) || ends(7)) return false;

        next("8 clock branches");
        for (unsigned i = 0; i < kBranchCount; ++i) branches_[i] = cc_.get(branchAt(i));
        up_ |= UpBranches;
        for (unsigned i = 0; i < kBranchCount; ++i) {
            cc_.set(branchAt(i), 1);
            if (cc_.wait(branchAt(i), 1u << 31, 0, 500, 10)) continue;
            if (kBranches[i].waited || gCareful) camera_log("clock %s stays off: %08x%s", kBranches[i].name, cc_.get(branchAt(i)), kBranches[i].waited ? "" : " (as in Linux)");
            if (kBranches[i].waited) return false;
        }
        if (ends(8)) return false;

        next("9 first reads of CSID, TFE and PHY");
        const uint32_t csid = csid_.get(0), vfe = vfe_.get(0);
        const bool answers = csid && csid != 0xffffffffu && vfe && vfe != 0xffffffffu;
        if (!answers || gCareful) camera_log("CSID %08x, TFE %08x, PHY %08x%s", csid, vfe, phy_[camera].get(0x1000), answers ? "" : ": NO ANSWER");
        if (!answers) return false;
        return !ends(9);
    }

    // Step 11: the receiver, the writer with its first two addresses, the PHY. The translation is on, the sensor still silent.
    bool ready(uint32_t first, uint32_t second)
    {
        next("11 receiver, writer, PHY");
        const Board &b = *board_;
        up_ |= UpReceiver;
        csid_.put(TopClear, 9);
        csid_.put(TopMask, 9);
        csid_.put(BufClear, Rdi0Done);
        csid_.put(BufMask, Rdi0Done);
        csid_.put(IrqCommand, 1);
        csid_.put(ResetConfig, 0x11);
        csid_.put(ResetCommand, 5);
        const bool reset = csid_.wait(TopStatus, 1, 1, 500000, 200);
        if (!reset) camera_log("the CSID does not say that its reset is done: %08x", csid_.get(TopStatus));
        csid_.put(TopClear, 1);
        csid_.put(IrqCommand, 1);
        if (!reset) return false;

        up_ |= UpWriter;
        vfe_.put(0x1008, 0x7ffffff);
        vfe_.put(0x1128, 0);
        vfe_.put(kWriter + 0x08, frameBytes(b) >> 8);                       // from one frame to the next, not used with one address each
        vfe_.put(kWriter + 0x0c, 0xffff);
        vfe_.put(kWriter + 0x14, 0xffff);
        vfe_.put(kWriter + 0x18, 0);
        vfe_.put(kWriter + 0x38, 0);
        vfe_.put(kWriter + 0x3c, 1);
        vfe_.put(kWriter + 0x30, 0);
        vfe_.put(kWriter + 0x34, 1);
        vfe_.put(kWriter + 0x60, 1);
        vfe_.put(kWriter + 0x64, 0xffffffff);
        vfe_.put(kWriter + 0x00, 1u | 1u << 16);
        vfe_.put(kWriter + 0x04, first >> 8);
        vfe_.put(kWriter + 0x04, second >> 8);

        csid_.put(RxConfig0, 3u | 0x3210u << 4 | (b.phyIndex + 1) << 20);   // four lanes, in order, from this PHY
        csid_.put(RxConfig1, 1);
        csid_.put(RdiConfig0, 1u << 5 | 1u << 6 | 1u << 8 | 0xfu << 12 | 0x2bu << 16);  // RAW10 as it comes, channel 0
        csid_.put(RdiConfig1, 1u << 15);
        csid_.put(RdiPixelStore, 4u << 1 | 1);
        csid_.put(RdiControl, 0);
        csid_.set(RdiConfig0, 1u << 31);
        csid_.put(RxClear, 0xffffffff);
        csid_.put(RxMask, 0xffffffff);                                      // to be read; no interrupt line is used
        csid_.put(RdiClear, 0xffffffff);
        csid_.put(RdiMask, 0xffffffff);
        csid_.put(BufClear, Rdi0Done);
        csid_.put(BufMask, Rdi0Done);
        csid_.put(TopMask, 0xd);
        csid_.put(IrqCommand, 1);
        for (unsigned i = 0; i < 2; ++i) taken();
        csid_.put(RupCommand, Rdi0);
        csid_.put(UpdateCommand, 1);
        csid_.put(RdiControl, 1);

        up_ |= UpPhy;
        const Window &phy = phy_[camera_];
        const uint32_t settle = settleCount(b.linkHz, 400000000);
        auto control = [&phy](unsigned i, uint32_t value) {phy.put(0x1000 + 4 * i, value);};
        control(0, 1);
        camera_pause(6000);
        control(0, 0);
        control(6, 2);
        const uint32_t version = (phy.get(0x1138 + 48) & 0xff) | (phy.get(0x1138 + 52) & 0xff) << 8 | (phy.get(0x1138 + 56) & 0xff) << 16 | phy.get(0x1138 + 60) << 24;
        control(5, 0xd5);                                                   // the clock lane and four data lanes
        control(6, 1);
        control(7, 2);
        control(0, 0);
        control(7, 0x7a);
        control(6, 1);
        for (const uint32_t lane : kLaneAt) {
            const LaneStep *step = lane == kClockLaneAt ? kClockLane : kDataLane;
            for (unsigned n = lane == kClockLaneAt ? sizeof kClockLane / sizeof *step : sizeof kDataLane / sizeof *step; n--; ++step) {
                phy.put(lane + step->at, step->at == kSettleAt ? settle : step->value);
                if (step->waitUs) camera_pause(step->waitUs);
            }
        }
        for (unsigned i = 11; i <= 21; ++i) control(i, 0);
        const bool kept = phy.get(0x1000 + 20) == 0xd5 && phy.get(kSettleAt) == settle;
        if (!kept || gCareful) camera_log("PHY %u: version %08x, settle %u%s; receiver %08x, writer %08x", b.phyIndex, version, settle, kept ? "" : " NOT KEPT", csid_.get(RxConfig0),
                   vfe_.get(kWriter));
        return kept;
    }

    // The writer's next address. It takes it at the start of the next frame.
    void queue(uint32_t address) const
    {
        vfe_.put(kWriter + 0x04, address >> 8);
        taken();
    }
    void taken() const
    {
        csid_.put(AupCommand, Rdi0);
        csid_.put(UpdateCommand, 1);
    }

    struct Seen {bool started, ended, stored; uint32_t receiver;};
    Seen look() const
    {
        const uint32_t top = csid_.get(TopStatus), buf = csid_.get(BufStatus), rdi = csid_.get(RdiStatus), rx = csid_.get(RxStatus);
        if (top | buf | rdi | rx) {
            if (top) csid_.put(TopClear, top);
            if (buf) csid_.put(BufClear, buf);
            if (rdi) csid_.put(RdiClear, rdi);
            if (rx) csid_.put(RxClear, rx);
            csid_.put(IrqCommand, 1);
        }
        return {(rdi & 1u << 12) != 0, (rdi & 1u << 9) != 0, (buf & Rdi0Done) != 0, rx};
    }

    // Nothing more goes to memory after this. The sensor may still send.
    void quiet()
    {
        if (up_ & UpWriter) vfe_.put(kWriter, 0);
        if (up_ & UpReceiver) {
            csid_.put(RdiControl, 0);
            csid_.clear(RdiConfig0, 1u << 31);
            csid_.put(RupCommand, Rdi0);
            csid_.put(UpdateCommand, 1);
            csid_.put(RxMask, 0);
            csid_.put(RdiMask, 0);
            csid_.put(BufMask, 0);
            csid_.put(TopMask, 0);
        }
        if (up_ & (UpWriter | UpReceiver)) camera_pause(1000);              // what is on its way arrives
        if (up_ & UpPhy) {
            phy_[camera_].put(0x1000 + 20, 0);
            phy_[camera_].put(0x1000 + 24, 0);
            phy_[camera_].put(0x1000, 1);                                   // stays in reset: the other camera uses another PHY
            camera_pause(30);
        }
        up_ &= ~uint32_t(UpWriter | UpReceiver | UpPhy);
    }

    void off()
    {
        quiet();
        if (up_ & UpBranches) for (unsigned i = kBranchCount; i-- > 0;) cc_.change(branchAt(i), 1, branches_[i] & 1);
        if (up_ & UpTfe) (void)switchOff("TFE_0", kTfe0, tfe_);
        if (up_ & UpSources) for (unsigned i = 0; i < kSourceCount; ++i) if (cc_.get(sourceAt(i) + 4) != sources_[i]) (void)setSource(i, sources_[i]);
        if (up_ & UpPll3) pllOff(0x3000);
        if (up_ & UpPll0) pllOff(0x0000);
        if ((up_ & UpTitan) && !switchOff("TITAN_TOP", kTitanTop, titan_)) {
            camera_log("the camera's power domain stays on, so its clocks and the bus do too: without them the machine would stop");
            up_ = 0;                                                        // the next start finds it on and leaves it alone
            return;
        }
        if (up_ & UpAlways) for (unsigned i = 0; i < 4; ++i) if (cc_.get(kAlwaysOn[i]) != always_[i]) cc_.put(kAlwaysOn[i], always_[i]);
        if (up_ & UpAxi) gcc_.put(kGccHfAxi, axi_);
        if (up_ & UpBus) (void)rails_->votes.multimedia(false);
        up_ = 0;
    }
};

}  // namespace

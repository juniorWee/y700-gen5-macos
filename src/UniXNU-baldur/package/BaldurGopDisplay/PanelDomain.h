// SPDX-License-Identifier: BSD-2-Clause-Patent
// The display's own power domain, off while the panel sleeps and nobody else needs the controller. Android has it off in the dark, Linux as well, and the one
// port whose main supply goes off in its sleep (yzddmr6, SM8750, DpuCold.h) says that this is what lets it. With it goes everything the controller, the links'
// hosts and the transmitters were set to, so all of it is read before and written again after. Nobody here knows what the boot loader has set, so what is
// written back is not a list of numbers but what was found: a word that comes back as it was is left alone, one that differs and is a setting gets its old
// value, and one that differs and that nobody here knows is counted and named in the log. So a setting that this file misses shows.
//
// Blocks and their sizes: Linux drivers/gpu/drm/msm/disp/dpu1/catalog/dpu_13_0_kaanapali.h and dpu_kms_mdp_snapshot, which reads these very ranges; what is a
// setting: dpu_hw_{sspp_v13,lm,dspp,dsc_1_2,merge3d,intf,ctl,top,vbif}.c. Only blocks that the panel's own path names: the chip has a second domain for a second
// half of the controller, and nobody promises that a block behind it answers. The domain: gdsc.c with POLL_CFG_GDSCR, dispcc-kaanapali.c. The port to the memory
// is halted before (sde_hw_vbif.c, set_axi_halt), so that nothing is on its way when the power goes. The hosts' words: dsi_host.c and DpuCold.h.
//
// Down: leave() while the engines stand and the controller's clock still runs; off() once its clocks, its sources and the transmitters are off.
// Up: on(); controller() as soon as the controller's clock runs again; hosts() before the glass is spoken to.
// Io, further to PanelSleep.h:
//   uint32_t top(at), bus(at), gcc(at) and void ...(at, value): the display's first page, its port to the memory, the chip's main clock block
//   uint32_t *room(words): where the settings are kept, always the same place; nullptr: there is none
#pragma once
#include <stdint.h>

namespace baldur_panel {

template <class Io> class Domain {
public:
    explicit Domain(Io &with) : io(with) {}
    bool left = false, isOff = false;                               // left: the settings are kept and the port stands
    const char *failed = nullptr;
    uint32_t refused = 0;                                           // how often it could not be left
    uint32_t settings = 0, lost = 0, stubborn = 0, others = 0;      // the last way up: words that were compared, written again, did not take it, differ and are unknown
    static constexpr uint32_t kNamed = 8;
    uint32_t named[kNamed] = {}, names = 0;                         // the first of the last two: Space << 28 | where

    // false: nothing has changed.
    bool leave()
    {
        if (left) return true;
        words = io.room(kRoom);
        if (!words) return no("no room for the display's settings");
        if (!findPath()) return no("the panel's path through the controller is not as expected");
        uint32_t n = 0;
        if (!owesHosts) eachHost([&](Space space, uint32_t at, Kind) { words[n++] = get(space, at); });
        n = kHostRoom;
        eachController([&](Space space, uint32_t at, Kind) { if (n < kRoom) words[n] = get(space, at); ++n; });
        if (n > kRoom) return no("too many settings of the display");
        io.bus(kBusClock, io.bus(kBusClock) | 1);
        io.bus(kHalt, 1);
        for (uint32_t i = 0; i < 400; ++i, io.us(10))
            if (io.bus(kHalted) & 1) return left = owesHosts = true;
        io.bus(kHalt, 0);
        io.bus(kBusClock, words[kHostRoom + kTopWords]);
        return no("the display's port to the memory does not stop");
    }

    // false: its power is on, as before.
    bool off()
    {
        if (isOff) return true;
        if (!left) return false;
        for (uint32_t i = 0; i < 2; ++i) main[i] = io.gcc(kMain[i]), io.gcc(kMain[i], main[i] & ~1u);
        ran = 0;
        for (uint32_t i = 0; i < kBranches; ++i) {
            const uint32_t now = io.cc(kBranch[i]);
            if (!(now & 1) || now >> 31) continue;
            ran |= 1u << i;
            io.cc(kBranch[i], now & ~1u);
            if (!comes(kBranch[i], 1u << 31, 1u << 31)) return (void)clocks(), no("a bus clock of the display does not stop");
        }
        powered = 0;
        for (uint32_t i = 0; i < 2; ++i) {                          // the second half first
            const uint32_t at = kPower[i], now = io.cc(at);
            if (!(now >> 31)) continue;
            powered |= 1u << i;
            word[i] = now;
            if (now & kByHardware) io.cc(at, now & ~kByHardware), io.us(1);
            io.cc(at, (now & ~kByHardware) | kCollapse);
            if (!comes(at + kConfig, kIsDown, kIsDown)) return isOff = true, (void)on(), no("the display's domain does not go off");
        }
        return isOff = true;
    }

    // false: still off, to be asked again.
    bool on()
    {
        if (!isOff) return true;
        for (uint32_t i = 2; i-- > 0;) {
            if (!(powered & 1u << i)) continue;
            const uint32_t at = kPower[i];
            io.cc(at, word[i] & ~(kCollapse | kByHardware));
            if (!comes(at + kConfig, kIsUp, kIsUp)) {
                io.cc(at, (word[i] & ~kByHardware) | kCollapse);    // the next try begins from off
                return no("the display's domain does not come on");
            }
            io.us(1);
            if (word[i] & kByHardware) io.cc(at, word[i] & ~kCollapse);
        }
        if (!clocks()) return no("a bus clock of the display does not start");
        isOff = false;
        return true;
    }

    void controller()                                               // its clock runs
    {
        if (!left) return;
        settings = lost = stubborn = others = names = 0;
        io.bus(kHalt, 0);
        writeAgain(kHostRoom, [this](auto &&f) { this->eachController(f); });
        // What was written waits for the next picture's beginning, and for being announced (dpu_hw_ctl_trigger_flush_v1). The pipes are announced with the picture.
        uint32_t announced = 1u << 17 | 1u << 31;
        for (uint32_t i = 0; i < 8; ++i) if (mixers & 1u << i) announced |= 1u << kMixerBit[i];
        for (uint32_t i = 0; i < 4; ++i) if (mixers & 1u << i) io.mdp(path + 0x13c + 4 * i, 1u << 4), announced |= 1u << 29;
        if (packers) io.mdp(path + 0x104, packers), announced |= 1u << 22;
        if (mergers) io.mdp(path + 0x100, mergers), announced |= 1u << 23;
        io.mdp(path + 0x110, kPanelEngines);
        io.mdp(path + 0x18, announced);
        left = false;
    }

    void hosts()                                                    // before their reset, which keeps settings
    {
        if (!owesHosts) return;
        writeAgain(0, [this](auto &&f) { this->eachHost(f); });
        for (uint32_t side = 0; side < 2; ++side) if (io.dsi(side, 0x1e8) & 1) io.dsi(side, 0x1e4, 1);        // times are taken over only when told
        owesHosts = false;
    }

private:
    enum Space : uint32_t { kTop, kBus, kController, kHost0, kHost1 };
    static constexpr uint32_t kHostBytes = 0x394, kHostRoom = 2 * kHostBytes / 4, kRoom = 8192, kPacked[3] = {0x144, 0x150, 0x154}, kTopWords = 3;
    static constexpr uint32_t kBusClock = 0x004, kHalt = 0x208, kHalted = 0x20c;                                // VBIF: CLKON, AXI_HALT_CTRL0 and 1
    static constexpr uint32_t kMain[2] = {0x2701c, 0x27008};                                                    // gcc_disp_hf_axi_clk, gcc_disp_sf_axi_clk
    static constexpr uint32_t kBranch[] = {0xa024, 0xa014, 0xa004, 0x8030, 0xa028, 0x80c0, 0x80c4};             // vsync1, lut1, mdp1, mdp_ss_ip, ahb1, ahb_swi, ahb
    static constexpr uint32_t kBranches = sizeof kBranch / sizeof kBranch[0];
    static constexpr uint32_t kPower[2] = {0xb000, 0x9000}, kConfig = 4;                                        // disp_cc_mdss_core_int2_gdsc, disp_cc_mdss_core_gdsc
    static constexpr uint32_t kCollapse = 1, kByHardware = 2, kIsUp = 1u << 16, kIsDown = 1u << 15;
    static constexpr uint32_t kPaths = 6, kPanelEngines = 1u << 1 | 1u << 2, kEngine[2] = {0x18e000, 0x18f000}; // INTF 1 and 2
    static constexpr uint32_t kMixerBit[8] = {6, 7, 8, 9, 10, 20, 21, 27};
    static constexpr uint32_t kPipe[] = {0x2b000, 0x34000, 0x3d000, 0x46000, 0x97000, 0xa0000, 0xa9000, 0xb2000, 0xbb000, 0xc4000}, kRecord[2] = {0x1000, 0x3000};      // VIG 0-3, DMA 0-5
    static constexpr uint32_t kEvents = 0x110, kMasks = 0x02220202;                                             // a host's events: only their masks are settings

    enum Kind : uint8_t { kState, kSetting, kUnknown };                                                         // kState moves by itself, is a trigger, or PanelSleep.h's
    static constexpr bool within(uint32_t at, uint32_t from, uint32_t end) { return at >= from && at < end; }
    static constexpr Kind kind(bool state, bool setting) { return state ? kState : setting ? kSetting : kUnknown; }
    static constexpr Kind always(uint32_t) { return kSetting; }
    static constexpr Kind never(uint32_t) { return kUnknown; }
    static constexpr Kind ofTop(uint32_t at)                                                                    // events, tables, danger and safe
    {
        return kind(within(at, 0x08, 0x28) || at == 0x2c || within(at, 0x300, 0x30c) || at == 0x360 || at == 0x364,
                    at == 0x04 || at == 0x28 || within(at, 0x30, 0x90) || within(at, 0x2a8, 0x2fc) || within(at, 0x37c, 0x494));
    }
    static constexpr Kind ofPipe(uint32_t at) { return kind(at == 0x04 || within(at, 0x40, 0x68), !at || within(at, 0x10, 0x40) || within(at, 0x68, 0x84)); }
    static constexpr Kind ofRecord(uint32_t at) { return kind(within(at, 0x64, 0x78) || within(at, 0x98, 0xb4) || within(at, 0xcc, 0xe8), true); }  // addresses in use, statistics, events
    static constexpr Kind ofScaler(uint32_t at) { return kind(at == 0x4c, true); }                              // that one fetches its tables
    static constexpr Kind ofPacker(uint32_t at) { return kind(within(at, 0x04, 0x18), true); }
    static constexpr Kind ofPackerControl(uint32_t at) { return kind(false, at < 0x10); }
    static constexpr Kind ofEngine(uint32_t at)
    {
        return kind(!at || at == 0xac || at == 0xb0 || at == 0x184 || at == 0x26c,
                    within(at, 0x04, 0x6c) || at == 0x90 || at == 0xa8 || at == 0x170 || at == 0x174 || at == 0x25c || at == 0x274 || at == 0x27c);
    }
    static constexpr Kind ofPath(uint32_t at)
    {
        return kind(within(at, 0x18, 0x20) || at == 0x30 || at == 0xd0 || within(at, 0x100, 0x12c),
                    within(at, 0x00, 0x18) || within(at, 0x40, 0xd0) || within(at, 0xe4, 0x100) || within(at, 0x12c, 0x138));
    }
    static constexpr Kind ofHost(uint32_t at)                                                                   // the pattern generator is a state: it must stay off
    {
        return kind(at < 0x10 || within(at, 0x48, 0x50) || within(at, 0x68, 0x84) || within(at, 0x90, 0xa0) || at == 0xa8 || at == 0x114 || within(at, 0x118, 0x124) ||
                        within(at, 0x15c, 0x180) || at == 0x1e4 || at == 0x1ec,
                    within(at, 0x10, 0x48) || within(at, 0x50, 0x68) || within(at, 0x84, 0x90) || at == 0xa0 || at == 0xa4 || within(at, 0xac, 0xc0) || at == 0xc4 || at == 0xc8 ||
                        at == 0xcc || at == 0x10c || at == kEvents || at == 0x124 || at == 0x130 || at == 0x144 || within(at, 0x194, 0x1c4) || within(at, 0x1cc, 0x1d8) || at == 0x1e8 ||
                        within(at, 0x1f8, 0x204) || within(at, 0x2a0, 0x2b8) || within(at, 0x2bc, 0x2c4) || within(at, 0x2c8, 0x2dc) || at == 0x310 || at == 0x330 || at == 0x390);
    }

    uint32_t get(Space space, uint32_t at)
    {
        switch (space) {
        case kTop: return io.top(at);
        case kBus: return io.bus(at);
        case kController: return io.mdp(at);
        default: return io.dsi(space - kHost0, at);
        }
    }
    void set(Space space, uint32_t at, uint32_t value)
    {
        switch (space) {
        case kTop: return io.top(at, value);
        case kBus: return io.bus(at, value);
        case kController: return io.mdp(at, value);
        default: return io.dsi(space - kHost0, at, value);
        }
    }

    // f(space, where, what it is), always in the same order.
    template <class F> void eachHost(F &&f)
    {
        for (uint32_t side = 0; side < 2; ++side)
            for (uint32_t at = 0; at < kHostBytes; at += 4) f(Space(kHost0 + side), at, ofHost(at));
    }
    template <class F> void eachController(F &&f)
    {
        const auto block = [&](Space space, uint32_t from, uint32_t bytes, Kind (*what)(uint32_t)) {
            for (uint32_t at = 0; at < bytes; at += 4) f(space, from + at, what(at));
        };
        for (const uint32_t at : kPacked) f(kTop, at, kSetting);                                                    // the packed pictures' kind (msm_mdss.c)
        block(kBus, kBusClock, 4, always);                                                                      // here, because leave() looks for it
        block(kBus, 0x20, 0x10, always), block(kBus, 0xac, 0x2c, always), block(kBus, 0x160, 8, always), block(kBus, 0x550, 0x80, always);
        block(kController, 0, 0x494, ofTop);
        for (uint32_t i = 0; i < sizeof kPipe / sizeof kPipe[0]; ++i) {
            block(kController, kPipe[i], 0x84, ofPipe);
            for (const uint32_t record : kRecord) block(kController, kPipe[i] + record, 0x180, ofRecord);
            if (i < 4) block(kController, kPipe[i] + 0x1800, 0x100, always), block(kController, kPipe[i] + 0x2000, 0xec, ofScaler);
        }
        for (uint32_t i = 0; i < 8; ++i) {
            if (!(mixers & 1u << i)) continue;
            block(kController, 0x103000 + 0x8000 * i, 0x310, always);
            if (i < 4) block(kController, 0x106700 + 0x8000 * i, 0xc4, always);                                 // the colour matrix; the tables behind it are not used (findPath)
            block(kController, 0x108000 + 0x8000 * i, 0x2c, never), block(kController, 0x1080c0 + 0x8000 * i, 0x24, always);
        }
        for (uint32_t i = 0; i < 8; ++i) {
            if (!(packers & 1u << i)) continue;
            const uint32_t at = 0x181000 + 0x2000 * (i / 2), half = i & 1;
            block(kController, at, 8, always), block(kController, at + 0x100 + 0x100 * half, 0x100, ofPacker), block(kController, at + 0xf00 + 0x80 * half, 0x24, ofPackerControl);
        }
        for (uint32_t i = 0; i < 4; ++i) if (mergers & 1u << i) block(kController, 0x163000 + 0x1000 * i, 0x1c, always);
        for (const uint32_t engine : kEngine) block(kController, engine, 0x280, ofEngine);
        block(kController, path, 0x138, ofPath);
    }

    template <class Each> void writeAgain(uint32_t from, Each &&each)
    {
        uint32_t n = from;
        each([&](Space space, uint32_t at, Kind what) {
            const uint32_t was = words[n++], is = get(space, at);
            ++settings;
            if (is == was || what == kState) return;
            if (what == kSetting) ++lost, set(space, at, was);
            else ++others, name(space, at);
        });
        n = from;
        each([&](Space space, uint32_t at, Kind what) {
            const uint32_t was = words[n++], care = space >= kHost0 && at == kEvents ? kMasks : ~0u;
            if (what == kSetting && ((get(space, at) ^ was) & care)) ++stubborn, name(space, at);
        });
    }
    void name(Space space, uint32_t at) { if (names < kNamed) named[names++] = uint32_t(space) << 28 | at; }

    bool findPath()
    {
        uint32_t found = 0;
        for (uint32_t i = 0; i < kPaths; ++i) {
            const uint32_t at = 0x1f000 + 0x1000 * i;
            if (io.mdp(at + 0xf4) & kPanelEngines) path = at, ++found;
        }
        if (found != 1) return false;
        mixers = io.mdp(path + 0x130), packers = io.mdp(path + 0xe8), mergers = io.mdp(path + 0xe4);
        if (!mixers || mixers >> 8 || packers >> 8 || mergers >> 4) return false;
        for (uint32_t i = 0; i < 4; ++i)                            // a curve or a gamut lives in tables that cannot be read like words
            if (mixers & 1u << i && ((io.mdp(0x105000 + 0x8000 * i + 0x17c0) & 1) || (io.mdp(0x105000 + 0x8000 * i + 0x1000) & 1))) return false;
        return true;
    }

    bool clocks()
    {
        bool all = true;
        for (uint32_t i = kBranches; i-- > 0;) {
            if (!(ran & 1u << i)) continue;
            io.cc(kBranch[i], io.cc(kBranch[i]) | 1);
            all = comes(kBranch[i], 1u << 31, 0) && all;
        }
        for (uint32_t i = 0; i < 2; ++i) io.gcc(kMain[i], main[i]);
        return all;
    }
    bool comes(uint32_t at, uint32_t bit, uint32_t wanted)
    {
        for (uint32_t i = 0; i < 400; ++i, io.us(5)) if ((io.cc(at) & bit) == wanted) return true;
        return false;
    }
    bool no(const char *what) { failed = what; ++refused; return false; }

    Io &io;
    uint32_t *words = nullptr;
    bool owesHosts = false;
    uint32_t path = 0, mixers = 0, packers = 0, mergers = 0;
    uint32_t main[2] = {}, word[2] = {}, ran = 0, powered = 0;
};

}  // namespace baldur_panel

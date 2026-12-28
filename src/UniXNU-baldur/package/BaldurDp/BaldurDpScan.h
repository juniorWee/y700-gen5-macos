// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// The display controller's second path: memory -> DMA pipe -> mixer -> ping-pong -> INTF 0 (DisplayPort controller 0). Wider pictures than one mixer
// takes are drawn as two halves by two pipes and two mixers and joined by a 3D-merge block.
//
// Registers and their order: UniXNU-iceland package/IcelandDpuDirect.cpp (ed9dc17, dpoStart and friends; the same DPU 13.0; its offsets count from
// 0x9800000, these from 0x9801000). The two-mixer path: Linux dpu_hw_lm.c, dpu_hw_merge3d.c, dpu_hw_ctl.c (facts).
//
// The panel's own pipes, mixers, path and interfaces are only read. What is used here is taken from what no path of the controller names.
#include "BaldurDpBoard.h"
#include "BaldurDpIo.h"
#include "BaldurDpModes.h"

namespace {

struct Scan {
    static constexpr uint32_t kCtl = 0x1f000, kCtlStep = 0x1000, kCtls = 6, kDma = 0x97000, kDmaStep = 0x9000, kLm = 0x103000, kLmStep = 0x8000, kMerge = 0x163000;
    static constexpr uint32_t kIntf = 0x18d000, kVig0 = 0x2b000, kFrameCount = kIntf + 0xac, kLineCount = kIntf + 0xb0, kStatus = 0x14, kStatusClear = 0x18;
    static constexpr uint32_t kIntfStatus = kIntf + 0x1c0, kIntfClear = kIntf + 0x1c8, kUnderrun = 1u << 24;
    static constexpr uint32_t kDmaFlush[4] = {11, 12, 24, 25}, kLmFlush[8] = {6, 7, 8, 9, 10, 20, 21, 27};
    static constexpr uint8_t kZeroes[8] = {0x24, 0x28, 0x40, 0x44, 0x50, 0x54, 0x58, 0x60};

    Window mdp, smmu, bank;
    Journal<140> found;
    unsigned ctl, dma[2], lm, halves;
    uint32_t width, height, underruns, taking, lines;               // lines: of a whole frame
    uint64_t period;                                                // ns, of a frame
    bool running;

    bool open() {return mdp.open(kMdp, kMdpBytes);}
    uint32_t ctlAt(unsigned i) const {return kCtl + i * kCtlStep;}
    uint32_t dmaAt(unsigned i) const {return kDma + i * kDmaStep;}
    uint32_t lmAt(unsigned i) const {return kLm + i * kLmStep;}
    uint32_t frames() const {return mdp.get(kFrameCount);}

    // The controller's memory accesses must not be translated: they are given physical addresses, like the panel's.
    bool untranslated()
    {
        if (!smmu.open(0x15000000, 0x1000)) return false;
        const uint32_t id0 = smmu.get(0x20), id1 = smmu.get(0x24), page = id1 >> 31 ? 0x10000 : 0x1000, banks = 1u << (((id1 >> 28) & 7) + 1);
        bool ok = true;
        for (uint32_t i = 0; i < (id0 & 0xff) && i < 128; ++i) {
            const uint32_t match = smmu.get(0x800 + 4 * i);
            if (!(match >> 31) || ((match ^ 0x800) & ~(match >> 16) & 0x7fff)) continue;
            const uint32_t route = smmu.get(0xc00 + 4 * i), kind = (route >> 16) & 3;
            uint32_t control = kind != 1;
            if (kind == 0) {
                bank.va = 0;
                if (bank.open(0x15000000 + uint64_t(banks + (route & 0xff)) * page, 0x1000)) control = bank.get(0) & 1;
            }
            if (control) dp_log("SMMU entry %u translates the display's accesses (match %08x, route %08x)", i, match, route);
            ok = ok && !control;
        }
        return ok;
    }

    // Which blocks nobody uses. Reads only. wantTwo: a pair of mixers and two pipes.
    bool choose(bool wantTwo, bool tell)
    {
        uint32_t engines = 0, layers = 0, pipes = 0, freePaths = 0, merges = 0;
        for (unsigned i = 0; i < kCtls; ++i) {
            const uint32_t at = ctlAt(i), e = mdp.get(at + 0xf4), l = mdp.get(at + 0x130), p = mdp.get(at + 0x12c), f = mdp.get(at + 0xfc), m = mdp.get(at + 0xe4);
            if (e == ~0u) return false;
            if (tell && (e | l | p | f)) {
                dp_log("path %u in use: interfaces %x, mixers %x, pipes %x / %x, merge %x", i, e, l, p, f, m);
                for (uint32_t row = 0; row < 0xc0; row += 0x20) {  // the panel's blend stages (LAYER, EXT, EXT2, EXT3, EXT4): is a pipe of ours staged there?
                    uint32_t w[8];
                    for (unsigned k = 0; k < 8; ++k) w[k] = mdp.get(at + row + 4 * k);
                    dp_log("path %u words %02x: %08x %08x %08x %08x %08x %08x %08x %08x", i, row, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
                }
            }
            engines |= e, layers |= l, pipes |= p | f, merges |= m;
            if (!(e | l | p | f)) freePaths |= 1u << i;
        }
        if ((engines & 1) || (mdp.get(kIntf) & 1)) {
            dp_log("interface 0 is in use already (paths %x, engine %x)", engines, mdp.get(kIntf));
            return false;
        }
        halves = wantTwo ? 2 : 1;
        unsigned have = 0;
        for (unsigned i = 0; i < 4 && have < halves; ++i)
            if (!(pipes & 1u << i)) dma[have++] = i;
        ctl = kCtls;
        for (unsigned i = 1; i < kCtls && ctl == kCtls; ++i)
            if (freePaths & 1u << i) ctl = i;
        lm = 8;
        for (unsigned i = 4; i < 8 && lm == 8; i += 2)
            if (!(layers & 3u << i) && !(merges & 1u << (i / 2))) lm = i;
        if (have == halves && ctl < kCtls && lm < 8) return true;
        dp_log("no free display path (paths free %x, mixers used %x, pipes used %x)", freePaths, layers, pipes);
        return false;
    }

    struct Timing {uint32_t hsync, frame, vsync, hactive, start, end, activeEnd, polarity, config2, fetch;};
    static Timing timing(const Mode &m)
    {
        uint32_t w = m.w, hfp = m.hfp, hsw = m.hsw, hbp = m.hbp, vfp = m.vfp, vbp = m.vbp;
        const bool wide = wideBus(m);
        if (wide) {                                                 // two pixels a clock; the front porches move to the other side
            hbp = (hbp + hfp) / 2, hfp = 0, w /= 2, hsw /= 2;
            vbp += vfp, vfp = 0;
        }
        const uint32_t line = hsw + hbp + w + hfp, lines = m.vsw + vbp + m.h + vfp, first = hsw + hbp, start = (m.vsw + vbp) * line + first;
        Timing t = {line << 16 | hsw, lines * line, m.vsw * line, (first + w - 1) << 16 | first, start, (lines - vfp) * line - 1 - hfp, start + m.h * line - 1,
                    uint32_t(m.vneg) << 1 | m.hneg, 1u << 4 | (wide ? 1u : 0u), 0};
        if (vbp + m.vsw < 24) {                                     // too little time before the first line: fetch in the front porch already
            const uint32_t need = 24 - (vbp + m.vsw), early = vfp < need ? vfp : need;
            t.fetch = early ? (lines - early) * line + 1 : 0;
        }
        return t;
    }
    uint32_t flushBits() const
    {
        uint32_t bits = 1u << 17 | 1u << 31;
        for (unsigned i = 0; i < halves; ++i) bits |= 1u << kDmaFlush[dma[i]] | 1u << kLmFlush[lm + i];
        return halves == 2 ? bits | 1u << 23 : bits;
    }
    void flushAll()
    {
        mdp.put(ctlAt(ctl) + 0x110, 1);
        if (halves == 2) mdp.put(ctlAt(ctl) + 0x100, 1u << (lm / 2));
        mdp.put(ctlAt(ctl) + 0x18, flushBits());
    }
    void w(uint32_t at, uint32_t value) {found.put(mdp, at, value);}

    void pipe(unsigned which, uint32_t x, uint32_t w0, uint32_t h, uint32_t address, uint32_t stride, uint32_t danger)
    {
        const uint32_t at = dmaAt(which), rec = at + 0x1000, size = h << 16 | w0;
        w(at + 0x10, 0);
        for (uint32_t q = 0x28; q <= 0x38; q += 4) w(at + q, mdp.get(kVig0 + q));   // urgency and look-up tables: the panel's
        w(rec + 0x00, 0x000236ff);                                  // 8 bits each, blue lowest
        w(rec + 0x04, 0x03020001);
        w(rec + 0x08, 0x80000000);
        w(rec + 0x14, size);
        w(rec + 0x18, 0);
        w(rec + 0x1c, size);
        w(rec + 0x20, x);                                           // where in the whole picture, also for the right half (below)
        for (uint8_t z : kZeroes) w(rec + z, 0);
        w(rec + 0x4c, address);
        w(rec + 0x5c, stride);
        w(rec + 0x78, danger);
    }
    // The two mixers of a pair share one picture (source split): the right one takes what lies right of its partner's width. So the right pipe
    // stands at x = half the width, and both pipes are named on both mixers (Linux dpu_crtc.c, DPU_MIXER_SOURCESPLIT). With the right pipe at
    // x = 0 the right half stays black (seen on 2026-12-23).
    void mixer(unsigned which, uint32_t fromPipes, uint32_t w0, uint32_t h, bool right)
    {
        const uint32_t at = lmAt(which);
        w(at, (mdp.get(at) & ~(1u << 31)) | (right ? 1u << 31 : 0));
        w(at + 0x04, h << 16 | w0);
        w(at + 0x14, 0xc0c0);
        w(at + 0x1c, 0);
        w(at + 0x20, 0);
        w(at + 0x40, 0x100);
        w(at + 0x44, fromPipes);
        w(at + 0x48, 0x03ff0000);
        for (unsigned stage = 1; stage <= 10; ++stage)
            if (mdp.get(at + 0x44 + stage * 0x30) != 0xc0c0) w(at + 0x44 + stage * 0x30, 0xc0c0);
    }

    // Everything set, the interface on. Two mixers whenever one is too narrow or too slow for the picture (twoMixers).
    bool start(const Mode &m, uint32_t address, uint32_t stride)
    {
        if (running || !choose(twoMixers(m), false)) return false;
        const uint32_t c = ctlAt(ctl), part = m.w / halves, danger = mdp.get(kVig0 + 0x1000 + 0x78);
        const Timing t = timing(m);
        width = m.w, height = m.h;
        lines = t.frame / (t.hsync >> 16);
        period = 1000000000000ull / m.millihertz;
        underruns = 0;
        running = true;
        const uint32_t both = (halves == 2 ? dma[1] : 0xc0u) << 8 | dma[0];
        for (unsigned i = 0; i < halves; ++i) {
            pipe(dma[i], i * part, part, m.h, address + i * part * 4, stride, danger);
            mixer(lm + i, both, part, m.h, i == 1);
        }
        if (halves == 2) {
            w(kMerge + lm / 2 * 0x1000 + 4, 3);                     // side by side
            w(kMerge + lm / 2 * 0x1000, 0);
        }
        w(kIntf + 0x08, t.hsync);
        w(kIntf + 0x0c, t.frame);
        w(kIntf + 0x14, t.vsync);
        w(kIntf + 0x3c, t.hactive);
        w(kIntf + 0x1c, t.start);
        w(kIntf + 0x24, t.end);
        w(kIntf + 0x40, t.hactive);
        w(kIntf + 0x2c, t.start);
        w(kIntf + 0x34, t.activeEnd);
        w(kIntf + 0x44, 0);
        w(kIntf + 0x48, 0xff);
        w(kIntf + 0x4c, 0);
        w(kIntf + 0x50, t.polarity);
        w(kIntf + 0xa8, 3);                                         // count frames and lines
        if (t.fetch) w(kIntf + 0x170, t.fetch);
        w(kIntf + 0x04, (mdp.get(kIntf + 0x04) & ~(1u << 31)) | 3u << 29 | (t.fetch ? 1u << 31 : 0));
        w(kIntf + 0x90, 0x213f);
        w(kIntf + 0x60, t.config2);
        w(kIntf + 0x64, t.hactive);
        w(kIntf + 0x68, 0);
        w(kIntf + 0x25c, (mdp.get(kIntf + 0x25c) & ~0xfu) | lm);
        const uint32_t pipes = 1u << dma[0] | (halves == 2 ? 1u << dma[1] : 0), mixers = (halves == 2 ? 3u : 1u) << lm;
        w(c + 0x14, 0xfu << 28);
        w(c + 0xf4, 1);
        if (halves == 2) w(c + 0xe4, 1u << (lm / 2));
        w(c + 0xfc, pipes);
        w(c + 0x12c, pipes);
        w(c + 0x130, mixers);
        flushAll();
        mdp.put(kStatusClear, kUnderrun);
        mdp.put(kIntfClear, 1);
        mdp.put(kIntf, 1);
        const bool took = mdp.wait(c + 0x18, flushBits(), 0, 100000, 1000);
        dp_log("display path: pipe%s DMA %u%s -> mixer %u%s -> interface 0, path %u: %s (flush %08x)", halves == 2 ? "s" : "", dma[0], halves == 2 ? " and the next" : "", lm,
               halves == 2 ? " and the next, joined" : "", ctl, took ? "taken" : "NOT TAKEN", mdp.get(c + 0x18));
        return took;
    }
    // From the next refresh on: the picture at address, its rows stride bytes apart (0: as before). With baldur-dp-direct the address is one the
    // SMMU translates (BaldurDpDirect.h) and the stride the surface's own; the copy path's frames have the mode's width times four.
    void show(uint32_t address, uint32_t stride = 0)
    {
        if (!running) return;
        uint32_t bits = 1u << 17;
        for (unsigned i = 0; i < halves; ++i) {
            const uint32_t rec = dmaAt(dma[i]) + 0x1000;
            if (stride && mdp.get(rec + 0x5c) != stride) mdp.put(rec + 0x5c, stride);
            mdp.put(rec + 0x4c, address + i * (width / halves) * 4);
            bits |= 1u << kDmaFlush[dma[i]];
        }
        taking = bits;
        mdp.put(ctlAt(ctl) + 0x18, bits);
    }
    bool shown() const {return !running || !(mdp.get(ctlAt(ctl) + 0x18) & taking);}
    // The address pipe i reads now: it names the new one only after the flush is through and the frame has begun (mzakamin-hub/UniXNU-iceland and
    // package/BaldurGopDisplay/PanelScan.cpp: the pipe's +0x64; a fact of the chip under Linux).
    uint32_t reading(unsigned i) const {return running ? mdp.get(dmaAt(dma[i]) + 0x1064) : 0;}
    // The pipe's two error words (UniXNU-iceland reads them for its direct route; what each bit means is not known here): for the log.
    uint32_t errors(unsigned i, uint32_t *second) const
    {
        if (!running) return *second = 0;
        *second = mdp.get(dmaAt(dma[i]) + 0x10d0);
        return mdp.get(dmaAt(dma[i]) + 0x10cc);
    }

    // How far the frame under way is, ns: from the last refresh and to the next one. The line counter, as PanelScan.cpp has it for the panel.
    bool place(uint64_t *since, uint64_t *left) const
    {
        const uint32_t line = running ? mdp.get(kLineCount) & 0xffff : 0;
        if (!running || !lines || line >= lines) return false;
        *since = period * line / lines;
        *left = period - *since;
        return true;
    }

    // Frames the controller was too slow for, since start(); the marks are cleared.
    uint32_t late()
    {
        if (!running) return underruns;
        const bool top = mdp.get(kStatus) & kUnderrun, own = mdp.get(kIntfStatus) & 1;
        if (top) mdp.put(kStatusClear, kUnderrun);
        if (own) mdp.put(kIntfClear, 1);
        if (top || own) ++underruns;
        return underruns;
    }
    void stop()
    {
        if (!running) return;
        running = false;
        const uint32_t last = frames();
        mdp.put(kIntf, 0);
        for (unsigned i = 0; i < 60 && frames() == last; ++i) dp_pause(1000);
        const unsigned words = found.undo(mdp, true);
        flushAll();
        dp_log("display path given back (%u registers)", words);
    }
};

}  // namespace

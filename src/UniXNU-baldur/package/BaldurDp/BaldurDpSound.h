// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// The monitor's sound: what its EDID offers, and the part of the DisplayPort controller that packs the audio DSP's samples between the lines.
// The samples do not pass through here: the DSP sends them to the controller by itself (package/BaldurAudio/BaldurAudioDp.cpp tells it to).
//
// Boot argument baldur-dp-audio: 0 nothing (default), 1 looks and logs what it would write, 2 works.
//
// Registers, values and their order: UniXNU-iceland drivers/xnu/bsd/dev/hakios_iceland_dp.c (a059578), which has played sound on the same chip; names and
// meanings also in Linux drm/msm dp_audio.c and dp_reg.h (facts). They lie in the link block: with the link's clock off nothing here is touched.
//
// The DSP's stream stands on the controller's clock. So the stream is closed before the audio engine goes off, and the engine is off before
// the link or the mode changes. A monitor may be gone at any moment; that wait has an end, too.
#include "BaldurDpLink.h"

#ifdef BALDUR_DP_MODEL
#define dp_sound_log(format, ...) dp_log("DpAudio: " format, ##__VA_ARGS__)
#else
#define dp_sound_log(format, ...) IOLog("BALDUR DpAudio: " format "\n", ##__VA_ARGS__)
#endif

namespace {

enum : uint32_t {                                                   // link block
    kSoundLevels = 0x044, kSoundEngine = 0x200, kSoundStatus = 0x204, kSoundClock = 0x210, kSoundPackets = 0x228, kSoundPackets2 = 0x22c,
    kSoundTimeStamp = 0x230, kSoundStream = 0x240, kSoundCopy = 0x278, kSoundIsrc = 0x290, kSoundInfo = 0x2a8,
};

// ---- the EDID ------------------------------------------------------------------------------------------------------------------------

struct SoundOffer {
    bool basic, pcm;                                                // basic: 2 channels, 16 bits, up to 48 kHz; pcm: a descriptor says the same
    uint8_t channels, rates, sizes;                                 // of that descriptor: bits 0.. are 32, 44.1, 48, 88.2, 96, 176.4, 192 kHz; 16, 20, 24 bits
    unsigned descriptors, blocks;                                   // all formats together; CTA blocks with a good sum
    bool enough() const {return basic || pcm;}                      // for 48 kHz, 2 channels, 16 bits
};

inline void readSound(const uint8_t *e, unsigned bytes, SoundOffer &o)
{
    memset(&o, 0, sizeof o);
    for (unsigned b = 1; b * 128 + 128 <= bytes; ++b) {
        const uint8_t *x = e + 128 * b;
        if (x[0] != 0x02 || !edidBlockSums(x)) continue;            // CTA-861
        ++o.blocks;
        if (x[1] >= 2 && (x[3] & 0x40)) o.basic = true;
        const unsigned end = x[1] >= 3 && x[2] >= 4 && x[2] <= 127 ? x[2] : 4;
        for (unsigned i = 4; i < end; i += (x[i] & 31u) + 1)
            for (unsigned k = 1; (x[i] >> 5) == 1 && k + 2 <= (x[i] & 31u) && i + k + 2 < end; k += 3) {
                const uint8_t *d = x + i + k;                       // a short audio descriptor
                ++o.descriptors;
                if ((d[0] >> 3 & 15) != 1 || (d[0] & 7) < 1 || !(d[1] & 4) || !(d[2] & 1)) continue;
                if (o.pcm && (d[0] & 7) + 1 <= o.channels) continue;
                o.pcm = true;
                o.channels = uint8_t((d[0] & 7) + 1);
                o.rates = d[1] & 0x7f;
                o.sizes = d[2] & 7;
            }
    }
}

// What macOS shows. Some adapters state "--" or one letter many times.
inline const char *soundName(const ModeList &list)
{
    bool letter = false, varied = false;
    for (unsigned i = 0; list.name[i]; ++i) {
        const char c = list.name[i];
        letter = letter || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
        varied = varied || c != list.name[0];
    }
    return letter && varied ? list.name : "DisplayPort";
}

// ---- the controller ------------------------------------------------------------------------------------------------------------------

struct SoundSink {                                                  // who makes the DSP send
    void *context;
    bool (*open)(void *context, const ModeList &list);              // the engine runs: the stream may be opened; false: nobody is there
    bool (*close)(void *context, bool leaves, uint32_t ms);         // true: the DSP sends nothing any more. leaves: the monitor goes, not only the mode
};

struct Sound {
    static constexpr uint32_t kCloseMs = 1000;
    struct Write {uint32_t at, value;};

    uint32_t level;
    SoundSink sink;
    SoundOffer offer;
    Journal<20> found;
    bool on, known;                                                 // the engine runs; the sink knows this monitor

    void look(const uint8_t *edid, uint32_t bytes)                  // a new monitor
    {
        if (!level) return;
        readSound(edid, bytes, offer);
        dp_sound_log("capability: %u CTA blocks, basic audio %s, %u descriptors, stereo PCM at 48 kHz %s%s", offer.blocks, offer.basic ? "yes" : "no",
                     offer.descriptors, offer.pcm ? "described" : "not described", offer.enough() ? "" : ": this monitor has no sound for us");
        if (offer.pcm) dp_sound_log("capability: PCM up to %u channels, rates %02x, sizes %x", offer.channels, offer.rates, offer.sizes);
    }

    // Headers of the packets with their parity bytes, then what the monitor needs to make its clock from the link's.
    static unsigned plan(const Window &w, unsigned rate, unsigned lanes, Write *out)
    {
        unsigned n = 0;
        const auto add = [&](uint32_t at, uint32_t value) {out[n++] = {at, value};};
        const bool isrc = w.get(kSoundIsrc + 4) >> 16 & 0xff;       // somebody has set this packet up: it stays as it is
        add(kSoundPackets, w.get(kSoundPackets) | 1u << 1 | 1u << 2 | 1u << 5 | (isrc ? 0 : 1u << 6) | 1u << 20);
        add(kSoundPackets2, w.get(kSoundPackets2) & ~3u);
        add(kSoundStream, 0xce020000), add(kSoundStream + 4, 0x67010000);
        add(kSoundTimeStamp, 0x67010000), add(kSoundTimeStamp + 4, 0x33443517);
        add(kSoundInfo, 0x84840000), add(kSoundInfo + 4, 0x3344d71b);
        add(kSoundCopy, 0xd8050000), add(kSoundCopy + 4, 0x00004b0f);
        if (!isrc) add(kSoundIsrc, 0x71060000), add(kSoundIsrc + 4, 0x00004b0f);
        add(kSoundClock, 0x80004100u | (rate & 3) << 4);
        add(kSoundLevels, (w.get(kSoundLevels) & 0xfe0) | (lanes >= 4 ? 5 : lanes == 2 ? 8 : 14));
        return n;
    }

    void start(Link &link, const ModeList &list)                    // a picture is shown
    {
        if (!level || on || !offer.enough()) return;
        if (!link.linkBlockRuns()) {
            dp_sound_log("the link's clock is off: no sound");
            return;
        }
        const Window &w = link.link;
        Write write[16];
        const unsigned n = plan(w, link.rate, link.lanes, write);
        dp_sound_log("engine found: config %08x, status %08x, packets %08x %08x, clock %08x, levels %08x", w.get(kSoundEngine), w.get(kSoundStatus),
                     w.get(kSoundPackets), w.get(kSoundPackets2), w.get(kSoundClock), w.get(kSoundLevels));
        if (level < 2) {
            for (unsigned i = 0; i < n; ++i) dp_sound_log("would write %03x: %08x (is %08x)", write[i].at, write[i].value, w.get(write[i].at));
            dp_sound_log("would switch the engine on and give macOS \"%s\"; nothing is written (baldur-dp-audio=1)", soundName(list));
            return;
        }
        unsigned bad = 0;
        for (unsigned i = 0; i < n; ++i) found.put(w, write[i].at, write[i].value);
        for (unsigned i = 0; i < n; ++i) {
            const uint32_t reads = w.get(write[i].at);
            if (reads == write[i].value) continue;
            ++bad;
            dp_sound_log("engine: %03x reads %08x, written was %08x", write[i].at, reads, write[i].value);
        }
        found.change(w, kSoundEngine, 0, 1);
        on = true;
        dp_sound_log("engine on: %s, %u lanes, %u words set, %u read otherwise, config %08x, status %08x", kRateName[link.rate & 3], link.lanes, n, bad,
                     w.get(kSoundEngine), w.get(kSoundStatus));
        known = sink.open && sink.open(sink.context, list);
        if (known) return;
        dp_sound_log("no sound driver takes the monitor (it needs baldur-audio=2): the engine goes off again");
        off(link);
    }
    void off(Link &link)
    {
        on = false;
        if (!link.linkBlockRuns()) {                                // must not happen before stop(); the block has forgotten everything
            (void)found.undo(link.link, false);
            dp_sound_log("engine: the link's clock was off already");
            return;
        }
        link.link.clear(kSoundEngine, 1);
        const uint32_t config = link.link.get(kSoundEngine), status = link.link.get(kSoundStatus);
        const unsigned back = found.undo(link.link, true);
        dp_sound_log("engine off: config %08x, status %08x, %u words put back", config, status, back);
    }
    void stop(Link &link, bool leaves)                              // before anything about the link or the mode changes
    {
        if (!on && !(known && leaves)) return;
        const uint64_t from = dp_ms();
        if (known && !sink.close(sink.context, leaves, on ? kCloseMs : 0) && on)
            dp_sound_log("the stream is not closed after %u ms: the engine goes off all the same", unsigned(dp_ms() - from));
        if (leaves) known = false;
        if (on) off(link);
    }
    void tell(Link &link)
    {
        if (on && link.linkBlockRuns())
            dp_sound_log("engine: config %08x, status %08x, clock %08x", link.link.get(kSoundEngine), link.link.get(kSoundStatus), link.link.get(kSoundClock));
    }
};

}  // namespace

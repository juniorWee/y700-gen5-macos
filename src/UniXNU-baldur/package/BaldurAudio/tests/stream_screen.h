// SPDX-License-Identifier: BSD-2-Clause-Patent
// Part of stream_host.cpp, inside its namespace: a monitor on the USB-C connector. The DisplayPort driver as BaldurAudioDp.cpp sees it (its
// engine takes the DSP's samples; it says when that begins and waits before it ends), the DSP's two graphs for it, and a program that plays to
// the monitor through the plug-in's device.
//
// Checked: nothing of it exists without the boot argument; the graphs only run while the controller's engine does and a program plays (and up to
// 3 s longer); they are closed before the engine stops, in time; every sample that leaves is the one the audio server mixed for that moment,
// once, in order (to the last bit unless the piece is faded in or stretched to follow the clock).

struct Screen {
    // ---- the DisplayPort driver ----
    bool plugged, engine, refusedUs, late;          // late: a closing took longer than the driver waits
    char name[16], maker[4];
    uint32_t product;
    uint64_t longest;                               // the longest it had to wait, ticks
    std::deque<std::function<void()>> todo;
    Other cable;
    void connect(const char *n, const char *m, uint32_t p)
    {
        if (plugged) return;
        strlcpy(name, n, sizeof name); strlcpy(maker, m, sizeof maker);
        product = p;
        plugged = engine = true;
        refusedUs = !baldur_audio_dp_on(name, maker, product);
    }
    bool off(bool leaves)
    {
        const uint64_t from = gTicks;
        const bool closed = baldur_audio_dp_off(leaves, 1000);
        const uint64_t took = gTicks - from;
        if (took > longest) longest = took;
        if (took > 1010 * kMs) wrong("the DisplayPort driver waits too long", static_cast<int>(took / kMs));
        if (!closed) late = true;
        if (!closed && !troubled) wrong("the stream is not closed in time");
        if (closed && (running[0] || running[1] || opened[0] || opened[1]) && !troubled) wrong("the engine stops under an open stream");
        engine = false;
        return closed;
    }
    void disconnect() {if (plugged) {(void)off(true); plugged = false;}}
    void mode()                                     // another resolution: off, a new link, on again
    {
        if (!plugged) return;
        (void)off(false);
        IOSleep(350);
        engine = true;
        refusedUs = !baldur_audio_dp_on(name, maker, product);
    }
    void run(std::function<void()> f)               // one after the other, on the DisplayPort driver's own thread
    {
        todo.push_back(std::move(f));
        if (cable.alive) return;
        cable.start([this] {
            for (;;) {
                while (!todo.empty()) {
                    auto next = std::move(todo.front());
                    todo.pop_front();
                    next();
                }
                IOSleep(1);
            }
        });
    }
    void plug() {run([this] {connect("Mi Test", "XYZ", 0x1234);});}
    void other() {run([this] {connect("Other", "ABC", 0x0a0b);});}
    void pull() {run([this] {disconnect();});}
    void change() {run([this] {mode();});}

    // ---- the DSP's side ----
    struct Piece {uint64_t first, written; uint32_t frames; bool begins; int run;};
    struct Queued {uint32_t offset, token;};
    struct Played {uint64_t at; uint32_t token; int16_t s[2048];};
    bool opened[2], prepared[2], running[2], stopAsked[2];      // 0 the device's graph, 1 the stream's
    bool troubled, stuck, deaf, keepsDone;
    uint32_t configured[2], refuse, loseDone, commands, starts, holes;
    double slower = 1, nextAt;
    std::vector<Piece> pieces;                      // by token
    std::deque<Queued> queue;
    std::vector<Played> played;

    static uint32_t le(const uint8_t *p) {uint32_t v; memcpy(&v, p, 4); return v;}
    void done(uint32_t token)
    {
        if (loseDone) {--loseDone; return;}
        dsp.answer(token, 0x2003, WAR_OP_WRITE_DONE, {0, 1, dsp.mapped, 0, 0, 0});
    }
    void receive(uint32_t token, uint32_t op, const uint8_t *d, uint32_t bytes)
    {
        auto names = [&](uint32_t v) {for (uint32_t i = 0; i + 4 <= bytes; i += 4) if (le(d + i) == v) return true; return false;};
        const int graph = names(WAR_SG_DP) ? 1 : 0;
        ++commands;
        if (op == WAR_OP_GRAPH_STOP) stopAsked[graph] = true;
        if (dsp.deaf || deaf) return;
        if (refuse == op) {dsp.answer(token, 0x2003, WGPR_OP_BASIC_RESULT, {op, 5}); return;}
        uint32_t status = 0;
        switch (op) {
        case WAR_OP_GRAPH_OPEN:
            if (opened[graph]) status = 3;
            else configured[graph] = 0;
            opened[graph] = true;
            break;
        case WAR_OP_SET_CFG: ++configured[opened[1] ? 1 : 0]; break;
        case WAR_OP_GRAPH_PREPARE:
            if (!opened[graph] || configured[graph] != (graph ? 7u : 3u)) status = 3;
            else prepared[graph] = true;
            break;
        case WAR_OP_GRAPH_START:
            if (!prepared[graph]) {status = 3; break;}
            if (graph && !running[0]) wrong("the stream starts before its device");
            if (!engine && !late) wrong("the DSP is led to a controller that takes nothing");
            running[graph] = true;
            stopAsked[graph] = false;
            nextAt = static_cast<double>(gTicks) + 4 * kMs;
            ++starts;
            break;
        case WAR_OP_GRAPH_STOP:
            if (!graph && running[1] && !stopAsked[1]) wrong("the device stops under its stream");
            if (graph) {
                if (keepsDone) for (const Queued &q : queue) done(q.token);
                queue.clear();
            }
            running[graph] = prepared[graph] = false;
            break;
        case WAR_OP_GRAPH_CLOSE:
            if (running[graph] && !stopAsked[graph]) wrong("a running graph is closed", graph);
            if (graph) queue.clear();
            running[graph] = prepared[graph] = opened[graph] = false;
            break;
        case WAR_OP_WRITE: {
            const Queued q = {le(d) - static_cast<uint32_t>(BA_DMA_PA), token};
            if (le(d + 4) != BA_DSP_STREAM || le(d + 8) != dsp.mapped || le(d + 12) != 4096 || q.offset < BA_DP_DMA_OFFSET || (q.offset - BA_DP_DMA_OFFSET) % 4096 || q.offset + 4096 > BA_DMA_BYTES)
                wrong("a piece outside the monitor's part of the buffer", static_cast<int>(q.offset));
            if (!running[1] && !troubled) wrong("a piece for a stream that does not run");
            for (const Queued &x : queue) if (x.offset == q.offset) wrong("a piece still queued is used again");
            queue.push_back(q);
            if (queue.size() > 8) wrong("more than 8 pieces queued");
            return;
        }
        default: wrong("unknown opcode from the monitor's part", static_cast<int>(op)); return;
        }
        dsp.answer(token, 0x2003, WGPR_OP_BASIC_RESULT, {op, status});
    }
    void play()
    {
        if (!running[0] || !running[1] || !engine || stuck || dsp.crashed) {nextAt = static_cast<double>(gTicks); return;}
        if (static_cast<double>(gTicks) < nextAt) return;
        nextAt += 1024 * 500 * slower;
        if (queue.empty()) {++holes; return;}
        const Queued q = queue.front();
        queue.pop_front();
        Played p = {};
        p.at = gTicks;
        p.token = q.token;
        memcpy(p.s, gSamples + q.offset, 4096);
        played.push_back(p);
        done(q.token);
    }
    void crash() {running[0] = running[1] = opened[0] = opened[1] = false; queue.clear();}

    // ---- a program that plays to the monitor ----
    bool wanted, playing, absent, levelled;
    double next;
    uint64_t reached, wakeAt, quietAt, taken, cleaned, pullAfter, pullAt;     // pullAfter: the plug comes out that long after the program began
    uint32_t jitter = 1, cycles, lost, sessions;
    std::vector<int16_t> mixed;
    static constexpr unsigned kCount = 512;

    static float signal(uint64_t t, int channel)    // neither the speakers' nor the room's
    {
        const uint32_t k = static_cast<uint32_t>(t * (channel ? 1031u : 613u) % 48000u);
        const float x = static_cast<float>(k) / 48000.0f;
        return 0.5f * (x < 0.5f ? 4 * x - 1 : 3 - 4 * x);
    }
    void start() {wanted = true;}
    void stop()
    {
        wanted = false;
        if (!playing) return;
        playing = false;
        (void)sim_hal_monitor_stop();
        quietAt = gTicks;
    }
    void begin()
    {
        if (sim_hal_monitor_start()) {wrong("the plug-in does not start the monitor"); return;}
        double s = 0; uint64_t h = 0, seed = 0;
        sim_hal_monitor_time(&s, &h, &seed);
        next = floor(s + static_cast<double>(gTicks - h) / 500.0);
        // Not into what the program before wrote ahead: the plug-in would add the two up.
        const double first = next + kCount + sim_hal_monitor_offset();
        if (first < static_cast<double>(reached)) next += static_cast<double>(reached) - first;
        playing = true;
        ++sessions;
        wakeAt = gTicks;
        pullAt = pullAfter ? gTicks + pullAfter : 0;
    }
    void write()
    {
        float mix[2 * kCount];
        const double out = next + kCount + sim_hal_monitor_offset();
        const uint64_t t0 = static_cast<uint64_t>(out), from = sim_dp().consumed;
        if (mixed.size() < 2 * (t0 + kCount)) mixed.resize(2 * (t0 + kCount) + 96000);
        for (unsigned i = 0; i < kCount; ++i)
            for (int c = 0; c < 2; ++c) {
                const float v = mix[2 * i + static_cast<unsigned>(c)] = signal(t0 + i, c);
                if (t0 + i >= from) mixed[2 * (t0 + i) + static_cast<unsigned>(c)] = sim_hal_monitor_sample(t0 + i, c, v);
                else if (from < ~1ull) ++lost;
            }
        sim_hal_monitor_write(out, kCount, mix);
        reached = t0 + kCount;
        ++cycles;
        next += kCount;
        double s = 0; uint64_t h = 0, seed = 0;
        sim_hal_monitor_time(&s, &h, &seed);
        wakeAt = static_cast<uint64_t>(static_cast<double>(h) + (next - s) * 500.0) + chance() % (jitter * kMs);
    }
    void step()
    {
        const struct sim_dp s = sim_dp();
        // What was written ahead and never taken goes when a run ends.
        if (s.consumed == ~1ull) cleaned = taken;
        else {
            if (cleaned) for (size_t t = 2 * cleaned; t < mixed.size(); ++t) mixed[t] = 0;
            cleaned = 0;
            if (s.consumed < ~1ull) taken = s.consumed;
        }
        const bool device = server.loaded && sim_hal_monitor();
        if (playing && !device) {playing = false; quietAt = gTicks; if (chance() & 1) (void)sim_hal_monitor_stop();}     // the audio server lets go of a device that is gone
        if (device && wanted && !playing) begin();
        if (playing && !absent && gTicks >= wakeAt) write();
        if (pullAt && gTicks >= pullAt) {pullAt = 0; pull();}
        rules(s);
    }
    void rules(const struct sim_dp &s)
    {
        if (!s.exists) {if (commands || opened[0]) wrong("the DSP hears of a monitor without the boot argument"); return;}
        if (!plugged && s.plugged) {if (!cable.alive || todo.empty()) wrong("a monitor is announced that is not there");}
        if (gTicks % (100 * kMs) || troubled) return;
        if ((opened[0] || opened[1]) && !playing && gTicks - quietAt > 4500 * kMs) wrong("the monitor's stream runs and nobody plays");
        if (!s.up && s.consumed == ~0ull && !sim_dp_ring_silent()) wrong("the monitor's ring still holds sound");
    }
    // Every piece that was played against what was mixed. A frame is taken once: one that went into a piece nobody heard is silence afterwards,
    // and so is one that was taken before it was written.
    double least = 1e18, most = -1e18;
    uint64_t compare()
    {
        uint64_t compared = 0, bad = 0;
        const Piece *before = nullptr;
        uint32_t last = 0, reached = 0;
        auto take = [&](const Piece &x) {for (uint64_t t = 2 * x.first; t < 2 * (x.first + x.frames) && t < 2 * x.written && t < mixed.size(); ++t) mixed[t] = 0;};
        for (const Played &p : played) {
            const Piece &x = pieces[p.token];
            while (reached < p.token) take(pieces[reached++]);
            ++reached;
            if (before && before->run == x.run) {
                if (!x.begins && x.first != before->first + before->frames && p.token == last + 1) wrong("a piece does not follow the one before", static_cast<int>(p.token));
                if (p.token != last + 1 && !troubled) wrong("a piece is missing on the way", static_cast<int>(p.token));
            }
            before = &x;
            last = p.token;
            const double late = static_cast<double>(p.at - a->anchor) / 500.0 - static_cast<double>(x.first);
            if (late < least) least = late;
            if (late > most) most = late;
            for (unsigned i = 0; i < 1024 && !levelled; ++i)
                for (unsigned c = 0; c < 2; ++c) {
                    auto sample = [&](uint64_t t) {return t < x.written && 2 * t + c < mixed.size() ? mixed[2 * t + c] : 0;};
                    const double where = static_cast<double>(i) * (x.frames - 1) / 1023;
                    const uint64_t k = static_cast<uint64_t>(where);
                    double want = sample(x.first + k);
                    if (where > static_cast<double>(k)) want += (sample(x.first + k + 1) - want) * (where - static_cast<double>(k));
                    if (x.begins && i < 480) want = want * i / 480;
                    const double off = fabs(p.s[2 * i + c] - want);
                    if (off > (x.begins || x.frames != 1024 ? 2.0 : 0.0) && !bad++)
                        printf("    piece %u (run %d, %u frames%s) sample %u/%u: played %d, should be %.1f\n", p.token, x.run, x.frames, x.begins ? ", fades in" : "", i, c, p.s[2 * i + c], want);
                    if (want != 0) ++compared;
                }
            take(x);
        }
        if (bad) wrong("the monitor does not get what was mixed", static_cast<int>(bad));
        return compared;
    }
    int peak(uint64_t fromMs, uint64_t toMs, unsigned c) const
    {
        int most = 0;
        for (const Played &p : played)
            if (p.at >= fromMs * kMs && p.at < toMs * kMs) for (unsigned i = 0; i < 1024; ++i) if (abs(p.s[2 * i + c]) > most) most = abs(p.s[2 * i + c]);
        return most;
    }
} screen;
void screenReceive(uint32_t token, uint32_t op, const uint8_t *d, uint32_t bytes) {screen.receive(token, op, d, bytes);}
void screenCrash() {screen.crash();}

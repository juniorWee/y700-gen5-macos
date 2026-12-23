// SPDX-License-Identifier: BSD-2-Clause-Patent
// The whole sound path on the host, in virtual time: the audio server (a model) calls the real plug-in, the plug-in writes into the ring of
// the real driver thread (BaldurAudio.cpp), which talks GLINK and AudioReach to a simulated DSP and I2C to the chip model.
//
//   stream_host aw882xx_acf.bin            the scenarios below, then random trouble
//   stream_host aw882xx_acf.bin NAME       one scenario with the driver's log
//
// Checked in every 0.1 ms: an amplifier is only powered while the I2S clock runs; it becomes audible only while zeros play and more zeros
// are queued; it is inaudible before the clock stops; both open and close together; the status is read at least every 100 ms (185 when
// transfers hang); after a fault nothing is powered again. Afterwards: every sample the DSP played is exactly the one the audio server mixed for that moment
// (through the driver's filter), none lost, doubled or shifted.
#include "mock_kernel.h"
#include "stream_sim.h"
#include <deque>
#include <dispatch/dispatch.h>
#include <functional>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

static uint32_t simWrite(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint64_t address, uint32_t handle, uint32_t bytes);
#include "../BaldurAudioReach.h"
#define baldur_audio_ar_write simWrite
#include "../hal/SpeakerEffect.h"
#include "../BaldurAudio.cpp"

// The accelerometer on the same link has its own test (BaldurSensors/tests).

extern "C" void baldur_sensors_link(QcomGlink *, void (*)(void)) {}
extern "C" void baldur_sensors_service(uint32_t) {}
extern "C" uint32_t baldur_sensors_pace(uint32_t ms) {return ms;}
static uint32_t gTurned = 90;
extern "C" uint32_t baldur_panel_turn(void) {return gTurned;}
#undef baldur_audio_ar_write

extern "C" {
volatile int32_t native_audio_service[8];
kmod_info_t g_kernel_kmod_info;
void native_audio_service_static_init(void) {}
void sheng_audio_service_start(void) {native_audio_service[0] = 1; sim_hal_service_came();}
int sim_service_there(void) {return native_audio_service[0] == 1;}
}
SimTask *const kernel_task = nullptr;

namespace sim {

constexpr uint64_t kMs = 24000, kStep = 2400, kPeriodTicks = 240000;
struct Stop {};
struct Period {uint64_t number, playedAt; uint32_t token, run; bool warm, empty, tone; int16_t s[960];};

uint64_t gTicks = 40000 * kMs, gEnd;
bool gInStep, gVerbose, gWaitForThread;
long gMaps, gAllocations, gThreads, gBroken, gLines;
uint32_t gSeed = 1;
std::vector<std::pair<const char *, uint32_t>> gArguments;
std::vector<std::pair<uint64_t, std::function<void()>>> gEvents;
IOReturn (*gPower)(void *, void *, UInt32, IOService *, void *, vm_size_t);

uint32_t chance() {return (gSeed = gSeed * 1664525u + 1013904223u) >> 8;}
void wrong(const char *what, int i = -1)
{
    if (++gBroken <= 8) printf("    RULE BROKEN at %.1f ms: %s (%d)\n", gTicks / double(kMs), what, i);
}

alignas(16384) uint8_t gSmem[BA_SMEM_BYTES];
alignas(16384) uint8_t gSamples[BA_DMA_BYTES], gMutex[4096], gIpcc[4096], gSmmu[BA_SMMU_BYTES];
uint32_t &word(uint8_t *base, uint64_t at) {return *reinterpret_cast<uint32_t *>(base + at);}

void makeMemory()
{
    const uint32_t toc = BA_SMEM_BYTES - 0x1000, sizes[2] = {0x20000, 0x8000}, hosts[2] = {0u | BA_ADSP_PID << 16, 0xfffeu | 0xfffeu << 16};
    word(gSmem, toc) = 0x434f5424; word(gSmem, toc + 4) = 1; word(gSmem, toc + 8) = 2;
    for (uint32_t i = 0, at = 0x40000; i < 2; at += sizes[i++]) {
        const uint32_t e = toc + 32 + i * 48;
        word(gSmem, e) = at; word(gSmem, e + 4) = sizes[i]; word(gSmem, e + 12) = hosts[i]; word(gSmem, e + 16) = 64;
        word(gSmem, at) = 0x54525024; word(gSmem, at + 4) = hosts[i]; word(gSmem, at + 8) = sizes[i];
        word(gSmem, at + 12) = 32; word(gSmem, at + 16) = sizes[i];
    }
    // The apps SMMU as the tablet's boot log shows it.
    word(gSmmu, 0) = 0x2e0406; word(gSmmu, 0x20) = 122; word(gSmmu, 0x24) = 0x60000051;
    word(gSmmu, 0x800 + 8) = 0x80020800; word(gSmmu, 0xc00 + 8) = 2;
    word(gSmmu, 0x800 + 4 * 121) = 0x80000060; word(gSmmu, 0xc00 + 4 * 121) = 0x4f;
    word(gSmmu, 0x1000 + 4 * 0x4f) = 0x10000; word(gSmmu, 0x1000 + 4 * 2) = 0x20000; word(gSmmu, 0x80000 + 2 * 0x1000) = 1;
}

// ---- the DSP ------------------------------------------------------------------------------------------------------------------------

struct Dsp {
    struct Write {uint32_t offset, token; Period p; bool known;};
    bool booting, up, linked, crashed, deaf, lossy, stuck, clockLost, clockVote, keepsDone;
    bool opened[2], prepared[2], running[2];    // 0 speaker, 1 stream
    uint32_t configured, refuse, mapped, loseDone;
    uint64_t readyAt, frameworkAt, nextAt;
    double slower = 1;
    QcomSmem sm; QcomSmemPartition part; QcomSmp2p state; QcomGlink g; QcomGlinkChannel *c;
    uint8_t store[24 * 512];
    std::deque<Write> queue;
    std::deque<std::pair<uint64_t, std::vector<uint32_t>>> answers;
    std::vector<Period> played;
    std::vector<Period> sent;                   // by token
    Period current;
    int entry;

    static uint32_t le(const uint8_t *p) {uint32_t v; memcpy(&v, p, 4); return v;}
    volatile uint8_t *item(uint16_t id, uint32_t bytes)
    {
        uint32_t at = 0, size = 0;
        (void)qcom_smem_alloc(&sm, &part, id, bytes);
        if (qcom_smem_find(&sm, &part, id, &at, &size)) {wrong("shared memory full"); return nullptr;}
        return gSmem + at;
    }
    void boot()
    {
        booting = true;
        readyAt = gTicks + 180 * kMs;
        frameworkAt = readyAt + 700 * kMs;
    }
    void answer(uint32_t token, uint32_t port, uint32_t opcode, std::vector<uint32_t> payload)
    {
        std::vector<uint32_t> m = {6u << 4 | static_cast<uint32_t>(24 + 4 * payload.size()) << 8, 3u | 2u << 8, 1, port, token, opcode};
        m.insert(m.end(), payload.begin(), payload.end());
        answers.push_back({gTicks + 5 * kMs / 10 + chance() % kMs, m});
    }
    bool clock() const {return running[0] && !clockLost;}
    void receive(const uint8_t *m, uint32_t n)
    {
        const uint32_t port = le(m + 8), to = le(m + 12), token = le(m + 16), op = le(m + 20);
        const uint8_t *d = m + 24;
        const uint32_t bytes = n - 24;
        auto names = [&](uint32_t v) {for (uint32_t i = 0; i + 4 <= bytes; i += 4) if (le(d + i) == v) return true; return false;};
        const int graph = names(WAR_SG_SPEAKER) ? 0 : 1;
        if (deaf) {lossy = true; return;}
        if (refuse == op) {
            if (op == WAR_OP_PRM_REQUEST) answer(token, port, WAR_OP_PRM_REQUEST_DONE, {0, 5});
            else answer(token, port, WGPR_OP_BASIC_RESULT, {op, 5});
            return;
        }
        uint32_t status = 0;
        switch (op) {
        case WGPR_OP_APM_GET_SPF_STATE: answer(token, port, WGPR_OP_APM_SPF_STATE, {gTicks >= frameworkAt}); return;
        case WAR_OP_PRM_REQUEST:
            if (to != WAR_PRM_IID || port != WAR_PRM_IID) wrong("resource request not at the resource manager");
            if (names(WAR_CLK_PRI_MI2S_IBIT)) {clockVote = true; if (!names(3072000)) wrong("bit clock is not 3.072 MHz");}
            answer(token, port, WAR_OP_PRM_REQUEST_DONE, {0, 0});
            return;
        case WAR_OP_PRM_RELEASE: answer(token, port, WAR_OP_PRM_RELEASE_DONE, {0, 0}); return;
        case WAR_OP_GRAPH_OPEN: opened[graph] = true; break;
        case WAR_OP_SET_CFG: ++configured; break;
        case WAR_OP_MEM_MAP:
            if (le(d + 8) != static_cast<uint32_t>(BA_DMA_PA) || le(d + 12) != BA_DSP_STREAM || le(d + 16) != BA_DMA_BYTES) wrong("other memory mapped");
            mapped = 0x5a5a0001;
            answer(token, port, WAR_OP_MEM_MAP_DONE, {mapped});
            return;
        case WAR_OP_GRAPH_PREPARE:
            if (!opened[0] || !opened[1] || configured < 3) status = 3;
            else prepared[graph] = true;
            break;
        case WAR_OP_GRAPH_START:
            if (!prepared[graph]) status = 3;
            else running[graph] = true;
            nextAt = gTicks + 4 * kMs;
            break;
        case WAR_OP_GRAPH_STOP:
            if (graph == 0 && running[0])
                for (int i = 0; i < 2; ++i) if (!sim_chip_idle(i)) wrong("the clock stops under a powered amplifier", i);
            if (keepsDone) for (const Write &w : queue) done(w);        // some firmware hands them back
            if (graph == 1) queue.clear();
            running[graph] = prepared[graph] = false;
            break;
        case WAR_OP_GRAPH_CLOSE: opened[graph] = false; break;
        case WAR_OP_WRITE: {
            Write w = {};
            w.offset = le(d) - static_cast<uint32_t>(BA_DMA_PA);
            w.token = token;
            if (le(d + 4) != BA_DSP_STREAM || le(d + 8) != mapped || le(d + 12) != 1920 || w.offset % 1920 || w.offset + 1920 > BA_DMA_BYTES)
                wrong("a period outside the buffer");
            if (token < sent.size()) {w.p = sent[token]; w.known = true;}
            for (const Write &other : queue) if (other.offset == w.offset) wrong("a buffer still queued is used again");
            queue.push_back(w);
            if (queue.size() > 8) wrong("more than 8 periods queued", static_cast<int>(queue.size()));
            return;
        }
        default: wrong("unknown opcode", static_cast<int>(op)); return;
        }
        answer(token, port, WGPR_OP_BASIC_RESULT, {op, status});
    }
    void done(const Write &w)
    {
        if (loseDone) {--loseDone; return;}
        answer(w.token, kPort, WAR_OP_WRITE_DONE, {static_cast<uint32_t>(BA_DMA_PA) + w.offset, 1, mapped, 0, 0, 0});
    }
    void play()
    {
        if (!running[0] || !running[1] || stuck) return;
        if (gTicks < nextAt) return;
        nextAt += static_cast<uint64_t>(kPeriodTicks * slower);
        if (current.number && !current.empty) played.push_back(current);
        current = {};
        current.number = ~0ull;
        current.playedAt = gTicks;
        current.empty = true;
        if (queue.empty()) return;
        const Write w = queue.front();
        queue.pop_front();
        current = w.p;
        current.empty = false;
        current.playedAt = gTicks;
        memcpy(current.s, gSamples + w.offset, 1920);
        done(w);
    }
    void step()
    {
        if (!booting || crashed) return;
        if (!up && gTicks >= readyAt) {
            up = true;
            sm = {gSmem, BA_SMEM_BYTES};
            if (qcom_smem_partition(&sm, BA_ADSP_PID, 0, &part)) {wrong("no partition"); return;}
            qcom_smp2p_init_out(&state, reinterpret_cast<volatile uint32_t *>(item(BA_SMP2P_IN, QCOM_SMP2P_ITEM_BYTES)), BA_ADSP_PID, 0);
            entry = qcom_smp2p_add_entry(&state, "slave-kernel");
            (void)qcom_smp2p_update(&state, entry, 6, 6);
        }
        if (!up) return;
        uint32_t at = 0, size = 0;
        if (!linked && gTicks >= readyAt + 60 * kMs && !qcom_smem_find(&sm, &part, BA_ITEM_GLINK, &at, &size)) {
            volatile uint32_t *d = reinterpret_cast<volatile uint32_t *>(gSmem + at);
            uint32_t txAt = 0, txSize = 0;
            if (qcom_smem_find(&sm, &part, BA_ITEM_GLINK_TX, &txAt, &txSize)) return;
            const QcomGlinkFifo ours = {&d[3], &d[2], item(BA_ITEM_GLINK_RX, 0x4000), 0x4000}, theirs = {&d[1], &d[0], gSmem + txAt, txSize};
            qcom_glink_init(&g, ours, theirs, nullptr, nullptr);
            // Init clears the index the driver has already moved; put it back as a real DSP would find it.
            const QcomGlinkClient client = {[](void *, QcomGlinkChannel *, int) {}, [](void *s, QcomGlinkChannel *, const uint8_t *m, uint32_t n) {static_cast<Dsp *>(s)->receive(m, n);}};
            static uint8_t other[512];
            (void)qcom_glink_channel(&g, "IPCRTR", 512, 1, other, &client, this, 1);
            c = qcom_glink_channel(&g, "adsp_apps", 512, 20, store, &client, this, 1);
            linked = true;
        }
        if (!linked) return;
        (void)qcom_glink_poll(&g);
        play();
        while (!answers.empty() && gTicks >= answers.front().first && c->up) {
            const auto &m = answers.front().second;
            if (qcom_glink_send(&g, c, m.data(), static_cast<uint32_t>(m.size() * 4))) break;
            answers.pop_front();
        }
        sim_chips_clock(clock());
    }
    void crash()
    {
        crashed = true;
        running[0] = running[1] = false;
        sim_chips_clock(0);
        (void)qcom_smp2p_update(&state, entry, 1, 1);
    }
} dsp;

// ---- the audio server ---------------------------------------------------------------------------------------------------------------

struct Server {
    bool loaded, device, look, wanted, playing, absent;
    uint64_t loadAt = 40700 * kMs;              // when the audio server loads its plug-ins
    double next;
    uint64_t wakeAt, first;                     // the first frame that was mixed and must be heard
    uint32_t jitter = 1, cycles, lost;          // ms at most; samples that came after their period was sent
    std::vector<int16_t> mixed;                 // what each frame of the time line must sound like
    static constexpr unsigned kFrames = 512;
    SpeakerEffect effect;                       // the same as the plug-in's

    static float signal(uint64_t t, int channel)
    {
        const uint32_t k = static_cast<uint32_t>(t * (channel ? 1201u : 877u) % 48000u);        // sawtooth-free triangle, 877 and 1201 Hz
        const float x = static_cast<float>(k) / 48000.0f;
        return 0.6f * (x < 0.5f ? 4 * x - 1 : 3 - 4 * x);
    }
    double frameNow()
    {
        double s = 0; uint64_t h = 0, seed = 0;
        sim_hal_time(&s, &h, &seed);
        return s + (static_cast<double>(gTicks) - static_cast<double>(h)) / 500.0;
    }
    void start() {wanted = true;}               // an app plays; the server does as soon as there is a device
    void begin()
    {
        if (sim_hal_start()) {wrong("the plug-in does not start"); return;}
        playing = true;
        next = static_cast<double>(static_cast<uint64_t>(frameNow()));
        wakeAt = gTicks;
    }
    void stop()
    {
        wanted = false;
        if (!playing) return;
        playing = false;
        (void)sim_hal_stop();
    }
    void step()
    {
        if (!loaded && gTicks >= loadAt) {
            loaded = look = true;
            if (sim_hal_load()) wrong("the plug-in does not load");
        }
        if (look) {
            look = false;
            const int devices = sim_hal_devices(), bad = sim_hal_properties();
            if (devices != sim_service_there()) wrong("devices", devices);
            if (bad) wrong("the plug-in's properties", bad);
            device = devices > 0;
        }
        if (device && wanted && !playing) begin();
        if (!playing || absent || gTicks < wakeAt) return;
        float mix[2 * kFrames];
        const double out = next + kFrames + sim_hal_offset();
        const uint64_t t0 = static_cast<uint64_t>(out), taken = a->page->out_consumed;      // earlier frames are lost, by contract
        if (mixed.size() < 2 * (t0 + kFrames)) mixed.resize(2 * (t0 + kFrames) + 96000);
        for (unsigned i = 0; i < 2 * kFrames; ++i) mix[i] = signal(t0 + i / 2, i & 1);
        float heard[2 * kFrames];
        (void)speaker_effect(&effect, gEffect, mix, heard, kFrames);
        for (unsigned i = 0; i < kFrames; ++i)
            for (int c = 0; c < 2; ++c) {
                if (t0 + i >= taken) {
                    const int16_t v = sim_hal_sample(t0 + i, c, heard[2 * i + static_cast<unsigned>(c)]);
                    mixed[2 * (t0 + i) + static_cast<unsigned>(c)] = v;
                    if (v && !first) first = t0 + i;
                }
                else if (taken < kCleaning) ++lost;
            }
        sim_hal_write(out, kFrames, mix);
        ++cycles;
        next += kFrames;
        double s = 0; uint64_t h = 0, seed = 0;
        sim_hal_time(&s, &h, &seed);
        wakeAt = static_cast<uint64_t>(static_cast<double>(h) + (next - s) * 500.0) + chance() % (jitter * kMs);
    }
} server;
extern "C" void sim_devices_changed(void) {server.look = true;}

// ---- the rules ----------------------------------------------------------------------------------------------------------------------

struct Watch {
    bool audible[2], faulted;
    uint64_t since[2], openedAt, readAt, audibleTotal;
    long reads, opened;
    int powered;

    static bool zero(const Period &p)
    {
        if (p.empty) return true;
        for (int16_t s : p.s) if (s) return false;
        return true;
    }
    void step()
    {
        int on = 0;
        for (int i = 0; i < 2; ++i) {
            if (sim_chip_powered(i)) {
                ++on;
                if (!dsp.running[0] && !dsp.crashed) wrong("powered without the I2S clock", i);
                if (faulted) wrong("powered again after a fault", i);
            }
            const bool now = sim_chip_audible(i);
            if (now) ++audibleTotal;
            if (now == audible[i]) continue;
            audible[i] = now;
            since[i] = gTicks;
            if (now) {
                ++opened;
                if (!zero(dsp.current)) wrong("opened into sound", i);
                for (const auto &w : dsp.queue) {
                    Period p = {};
                    memcpy(p.s, gSamples + w.offset, 1920);
                    if (!zero(p)) wrong("sound queued while opening", i);
                }
                if (dsp.queue.size() < 2 && !sim_chips_bus_failed() && !dsp.lossy) wrong("hardly anything queued while opening", static_cast<int>(dsp.queue.size()));
            } else if (!a->why && !sim_chips_bus_failed() && !zero(dsp.current)) {
                wrong("closed into sound without trouble", i);
            }
        }
        if (audible[0] != audible[1] && gTicks - (since[0] > since[1] ? since[0] : since[1]) > 6 * kMs) wrong("only one side plays");
        const long now = sim_chip_status_reads();
        if (now != reads || !on) {reads = now; readAt = gTicks;}
        if (on == 2 && gTicks - readAt > (sim_chips_bus_failed() ? 185 : 100) * kMs) {wrong("status not read in time"); readAt = gTicks;}
        powered = on;
    }
} watch;

// Another thread of the kernel (the one that tells drivers of a shutdown). It runs when the simulation lets it and sleeps in virtual time.
struct Other {
    pthread_t thread;
    dispatch_semaphore_t go, back;
    std::function<void()> body;
    uint64_t wakeAt;
    bool alive, on;

    static void *main(void *s)
    {
        Other *o = static_cast<Other *>(s);
        dispatch_semaphore_wait(o->go, DISPATCH_TIME_FOREVER);
        o->body();
        o->alive = false;
        dispatch_semaphore_signal(o->back);
        return nullptr;
    }
    void start(std::function<void()> f)
    {
        body = std::move(f);
        go = dispatch_semaphore_create(0);
        back = dispatch_semaphore_create(0);
        alive = true;
        wakeAt = gTicks;
        pthread_create(&thread, nullptr, main, this);
    }
    void step()
    {
        if (!alive || gTicks < wakeAt) return;
        on = true;
        dispatch_semaphore_signal(go);
        dispatch_semaphore_wait(back, DISPATCH_TIME_FOREVER);
        on = false;
    }
    void sleep(uint64_t ticks)
    {
        wakeAt = gTicks + ticks;
        dispatch_semaphore_signal(back);
        dispatch_semaphore_wait(go, DISPATCH_TIME_FOREVER);
    }
} other;

void step()
{
    if (gInStep) return;
    gInStep = true;
    dsp.step();
    server.step();
    other.step();
    for (auto &e : gEvents)
        if (e.first && gTicks >= e.first) {e.first = 0; e.second();}
    watch.step();
    gInStep = false;
    if (gTicks >= gEnd) throw Stop();
}
void passTo(uint64_t until)
{
    if (gInStep) return;
    while (gTicks < until) {
        const uint64_t edge = (gTicks / kStep + 1) * kStep;
        gTicks = edge < until ? edge : until;
        if (gTicks % kStep == 0) step();
    }
}
void at(uint64_t ms, std::function<void()> f) {gEvents.push_back({ms * kMs, std::move(f)});}

// Every played period against what the audio server mixed. Returns the number of samples compared.
uint64_t compare(uint64_t *silent)
{
    // What each period that was sent has to sound like: the mix (each frame once), through the filter in the order of sending.
    BaldurSpeaker filter[2];
    uint32_t run = 0;
    for (Period &p : dsp.sent) {
        if (p.run != run) {run = p.run; memset(filter, 0, sizeof filter);}
        for (unsigned i = 0; i < 960; ++i) {
            const uint64_t t = 2 * p.number * 480 + (gTurned == 270 ? i ^ 1 : i);
            const int16_t in = t < server.mixed.size() ? server.mixed[t] : 0;
            p.s[i] = p.warm ? 0 : baldur_speaker(&filter[i & 1], in, BALDUR_TUNED && gEffect == 1);
            if (t < server.mixed.size()) server.mixed[t] = 0;
            if (!p.warm && !p.tone && !in) ++*silent;
        }
    }
    uint64_t compared = 0, bad = 0, last = 0;
    double least = 1e18, most = -1e18;
    for (const Period &p : dsp.played) {
        const double late = static_cast<double>(p.playedAt - a->anchor) / 500.0 - static_cast<double>(p.number * 480);
        if (last && p.token != last + 1 && dsp.sent[last].run == p.run && !dsp.lossy) wrong("a period is missing on the way", static_cast<int>(p.token - last));
        last = p.token;
        for (unsigned i = 0; i < 960 && !p.tone; ++i) {
            const int16_t want = dsp.sent[p.token].s[i];
            if (p.s[i] != want && !bad++) printf("    period %llu (run %u) sample %u: played %d, should be %d\n", p.number, p.run, i, p.s[i], want);
            if (!p.warm && want) ++compared;
        }
        if (!p.warm) {
            if (late < least) least = late;
            if (late > most) most = late;
        }
    }
    if (bad) {wrong("samples differ from what was mixed", static_cast<int>(bad)); }
    if (gVerbose && most > least) printf("    a frame plays %.1f to %.1f ms after its time\n", least / 48, most / 48);
    return compared;
}

}  // namespace sim
using namespace sim;

// ---- what the driver calls ----------------------------------------------------------------------------------------------------------

static uint32_t simWrite(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint64_t address, uint32_t handle, uint32_t bytes)
{
    Period p = {};
    p.number = a->next; p.token = token; p.run = a->starts; p.warm = a->warm;
    p.tone = p.run == 1 && a->tone && !a->serving;
    if (token != dsp.sent.size() && token + 1 != dsp.sent.size()) wrong("tokens do not follow", static_cast<int>(token));
    if (token == dsp.sent.size()) dsp.sent.push_back(p); else dsp.sent[token] = p;
    return (baldur_audio_ar_write)(out, capacity, port, token, address, handle, bytes);
}
uint64_t mach_absolute_time(void) {passTo(gTicks + 3); return gTicks;}
void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) {*ns = t * 125 / 3;}
void clock_interval_to_deadline(uint32_t n, uint32_t scale, uint64_t *deadline) {*deadline = gTicks + static_cast<uint64_t>(n) * scale * 3 / 125;}
void clock_timebase_info(mach_timebase_info_data_t *t) {t->numer = 125; t->denom = 3;}
struct IOLock {int held;};
IOLock *IOLockAlloc(void) {++gAllocations; return new IOLock{0};}
void IOLockLock(IOLock *l) {if (l->held++) wrong("lock taken twice");}
void IOLockUnlock(IOLock *l) {if (--l->held) wrong("lock not held");}
void IOLockWakeup(IOLock *, void *, bool) {}
int IOLockSleepDeadline(IOLock *l, void *event, AbsoluteTime until, UInt32)
{
    l->held = 0;
    while (gTicks < until && !*static_cast<bool *>(event)) passTo(gTicks + kStep < until ? gTicks + kStep : until);
    l->held = 1;
    return 0;
}
void *IOMallocZero(size_t n) {++gAllocations; return calloc(1, n);}
void *IOMallocZeroData(size_t n) {++gAllocations; return calloc(1, n);}
void IOFree(void *p, size_t) {free(p);}
bool PE_parse_boot_argn(const char *name, void *value, int bytes)
{
    for (const auto &p : gArguments) if (!strcmp(p.first, name) && bytes == 4) {memcpy(value, &p.second, 4); return true;}
    if (!strcmp(name, "baldur-audio-effect") && bytes == 4) {const uint32_t plain = 1; memcpy(value, &plain, 4); return true;}   // the other scenarios
    return false;
}
static thread_continue_t gThread;
kern_return_t kernel_thread_start(thread_continue_t f, void *, thread_t *) {++gThreads; gThread = f; return KERN_SUCCESS;}
IONotifier *registerPrioritySleepWakeInterest(IOReturn (*f)(void *, void *, UInt32, IOService *, void *, vm_size_t), void *, void *) {gPower = f; return nullptr;}

extern "C" {
void IOSleep(unsigned ms)
{
    const uint64_t ticks = ms * kMs + chance() % (kMs / 2);
    if (other.on) other.sleep(ticks); else passTo(gTicks + ticks);
}
void IODelay(unsigned us) {passTo(gTicks + us * 24);}
void IOLog(const char *format, ...)
{
    ++gLines;
    if (!gVerbose) return;
    printf("    [%9.1f] ", gTicks / double(kMs));
    va_list v; va_start(v, format); vprintf(format, v); va_end(v);
}
uint64_t sim_ticks(void) {return gTicks;}
int sim_pin(unsigned pin, unsigned function, unsigned, unsigned milliamps, int out)
{
    if (pin < BA_PIN_SCK || pin > BA_PIN_WS || out >= 0) wrong("a pin that is not ours", static_cast<int>(pin));
    if (pin == BA_PIN_SD0 && function) wrong("the feedback line on its function");
    if (pin == BA_PIN_SD1 && milliamps > 2) wrong("the data line driven hard");
    return 1;
}
void *sim_service_memory(uint32_t type) {IOBufferMemoryDescriptor *m = sheng_audio_memory(type); return m ? m->getBytesNoCopy() : nullptr;}
int sim_service_request(uint32_t selector) {return sheng_audio_request(selector);}
volatile uint32_t *baldur_audio_map(uint64_t pa, uint64_t bytes)
{
    ++gMaps;
    const struct {uint64_t pa, bytes; uint8_t *at;} known[] = {{BA_SMEM_PA, BA_SMEM_BYTES, gSmem}, {BA_SMEM_MUTEX_PA, 0x1000, gMutex},
        {BA_IPCC_PA, 0x1000, gIpcc}, {BA_DMA_PA, BA_DMA_BYTES, gSamples}, {BA_SMMU_PA, BA_SMMU_BYTES, gSmmu}};
    for (const auto &k : known) if (k.pa == pa && k.bytes == bytes) return reinterpret_cast<volatile uint32_t *>(k.at);
    wrong("unknown memory mapped");
    return nullptr;
}
int baldur_audio_dsp_look(unsigned) {return 0;}
int baldur_audio_dsp_start(unsigned stop, unsigned, volatile uint32_t *)
{
    IOSleep(900);
    if (stop == 1 || stop == 2) return 1;
    dsp.boot();
    return 0;
}
extern const uint8_t baldur_audio_acf[65536];
extern const uint32_t baldur_audio_acf_len;
uint8_t gAcf[65536] __asm__("_baldur_audio_acf");
uint32_t gAcfLength __asm__("_baldur_audio_acf_len");
}

// ---- scenarios ----------------------------------------------------------------------------------------------------------------------

struct Result {uint64_t compared, silent; bool done;};
static Result simulate(uint64_t seconds)
{
    Result r = {};
    makeMemory();
    sim_chips_init(gAcf, gAcfLength);
    gEnd = gTicks + seconds * 1000 * kMs;
    try {
        baldur_audio_start();
        if (gThread) gThread(nullptr, 0);
        r.done = true;                          // the thread has ended by itself
        for (;;) IOSleep(10);
    } catch (const Stop &) {}
    if (a && a->page) r.compared = compare(&r.silent);
    gBroken += sim_chip_broken();
    return r;
}

struct Scenario {const char *name; const char *what; uint64_t seconds; std::function<void()> prepare; std::function<const char *(const Result &)> expect;};
#define EXPECT(condition) if (!(condition)) return "expected: " #condition
static const std::vector<Scenario> scenarios = {
    {"off", "no boot argument: nothing at all", 3, [] {}, [](const Result &) -> const char * {
        EXPECT(!a && !gMaps && !gAllocations && !gThreads && !gLines && !sim_chip_transfers()); return nullptr;}},
    {"zero", "baldur-audio=0: nothing at all", 3, [] {gArguments = {{"baldur-audio", 0}};}, [](const Result &) -> const char * {
        EXPECT(!a && !gMaps && !gAllocations && !gThreads && !gLines && !sim_chip_transfers()); return nullptr;}},
    {"look", "level 1", 5, [] {gArguments = {{"baldur-audio", 1}};}, [](const Result &r) -> const char * {
        EXPECT(r.done && !dsp.booting && sim_chip_reset(0) && sim_chip_reset(1) && !watch.opened);
        EXPECT(!(word(gSmmu, 0x800) & 0x80000000u) && native_audio_stats[6] == 3 && !native_audio_requests[16]); return nullptr;}},
    {"play", "level 2: an app plays before there is a device, a pause under 5 s, a stop, a new start", 40, [] {
        gArguments = {{"baldur-audio", 2}};
        at(42000, [] {server.start();}); at(62000, [] {server.stop();}); at(64000, [] {server.start();}); at(66000, [] {server.stop();});
        at(75000, [] {server.start();});
    }, [](const Result &r) -> const char * {
        EXPECT(server.device && a->starts == 2 && watch.opened == 4 && r.compared > 2 * 48000 * 10 && !a->stalls && !a->broken && !native_audio_sync[0]);
        EXPECT(sim_chip_audible(0) && sim_chip_attenuation(0) == 224 && !a->page->out_late && !a->page->out_holes && !server.lost);
        EXPECT(word(gSmmu, 0x800) == 0x80801001u && word(gSmmu, 0x804) == 0x80201041u && word(gSmmu, 0xc00) == 0x4f); return nullptr;}},
    {"onset", "nothing of a sound is lost at its beginning (stream idle, then start)", 30, [] {
        gArguments = {{"baldur-audio", 2}}; at(60000, [] {server.start();});
    }, [](const Result &r) -> const char * {
        // The audio server writes a third of a second ahead: from the first frame it wrote everything must have been played.
        uint64_t begun = 0;
        for (const Period &p : dsp.played) if (!p.warm && !begun) begun = p.number * 480;
        printf("    first frame mixed %llu, ring played from %llu\n", server.first, begun);
        EXPECT(r.compared && begun && begun <= server.first && !server.lost); return nullptr;}},
    {"first", "the plug-in is loaded when the service is long there", 30, [] {
        gArguments = {{"baldur-audio", 2}}; server.loadAt = 55000 * kMs; at(56000, [] {server.start();});
    }, [](const Result &r) -> const char * {EXPECT(server.device && r.compared && watch.opened == 2 && !server.lost && !a->stalls); return nullptr;}},
    {"music", "with the effect, held the other way round: each side comes out of the other speaker", 40, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-audio-effect", 2}}; gTurned = 270; at(42000, [] {server.start();});
    }, [](const Result &r) -> const char * {
        EXPECT(r.compared > 2 * 48000 * 10 && (a->page->state & ShengAudioOutputShaped) && !a->stalls && !a->broken && !server.lost && server.effect.least < 1); return nullptr;}},
    {"dry", "level 3: the stream without amplifiers", 25, [] {
        gArguments = {{"baldur-audio", 3}}; at(42000, [] {server.start();});
    }, [](const Result &r) -> const char * {EXPECT(r.compared && !watch.opened && sim_chip_reset(0) && sim_chip_reset(1) && a->running); return nullptr;}},
    {"tone", "the test tone", 25, [] {gArguments = {{"baldur-audio", 2}, {"baldur-audio-tone", 1}};}, [](const Result &) -> const char * {
        int32_t left[2] = {0, 0}, right[2] = {0, 0}, n = 0; int64_t sum = 0;
        for (const Period &p : dsp.played) for (int i = 0; p.tone && !p.warm && i < 480; ++i) {
            const int half = n / (48000 / 2) ? 1 : 0;
            if (n < 48000) {left[half] = abs(p.s[2 * i]) > left[half] ? abs(p.s[2 * i]) : left[half]; right[half] = abs(p.s[2 * i + 1]) > right[half] ? abs(p.s[2 * i + 1]) : right[half];}
            sum += p.s[2 * i] + p.s[2 * i + 1]; ++n;
        }
        printf("    tone peaks: left %d then %d, right %d then %d, sum %lld\n", left[0], left[1], right[0], right[1], static_cast<long long>(sum));
        EXPECT(left[0] > (BALDUR_TUNED ? 6500 : 8000) && left[0] < 8400 && right[1] > (BALDUR_TUNED ? 6500 : 8000) && right[1] < 8400 && left[1] < 200 && right[0] < 10 && watch.opened == 2 && !a->running);
        return nullptr;}},
    {"stop1", "baldur-adsp=1", 25, [] {gArguments = {{"baldur-audio", 2}, {"baldur-adsp", 1}};}, [](const Result &r) -> const char * {
        EXPECT(r.done && !dsp.booting && sim_chip_reset(0) && server.loaded && !server.device); return nullptr;}},
    {"stop3", "baldur-adsp=3", 25, [] {gArguments = {{"baldur-audio", 2}, {"baldur-adsp", 3}}; at(42000, [] {server.start();});}, [](const Result &r) -> const char * {
        EXPECT(r.done && dsp.up && !dsp.c && sim_chip_reset(0) && !server.device); return nullptr;}},
    {"stop4", "baldur-adsp=4", 25, [] {gArguments = {{"baldur-audio", 2}, {"baldur-adsp", 4}};}, [](const Result &) -> const char * {
        EXPECT(dsp.c && dsp.c->up && !dsp.opened[0] && sim_chip_reset(0) && !server.device); return nullptr;}},
    {"oneamp", "one amplifier missing: the way to the wire is tried with a silent tone, then no device", 25, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-audio-tone", 1}}; at(40001, [] {sim_chips_bus(3, 300);}); at(42000, [] {server.start();});
    }, [](const Result &) -> const char * {
        EXPECT(a->loaded != 3 && !watch.opened && sim_chip_reset(0) && sim_chip_reset(1) && dsp.played.size() > 100 && !server.device);
        EXPECT(!dsp.opened[0] && !dsp.opened[1]); return nullptr;}},
    {"tonebad", "a protection trips during the test tone: no device, the way to the wire is closed again", 25, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-audio-tone", 1}};
        for (uint64_t ms = 41000; ms < 50000; ms += 10)
            at(ms, [ms] {
                static uint64_t tripped;
                if (!tripped && a->toneLeft && a->toneLeft < 70) {tripped = ms; sim_chips_trouble(0, 1u << 11);}
                if (tripped && ms == tripped + 70) watch.faulted = true;
            });
    }, [](const Result &) -> const char * {
        EXPECT(a->broken && watch.faulted && watch.opened == 2 && sim_chip_reset(0) && sim_chip_reset(1) && !server.device);
        EXPECT(!dsp.opened[0] && !dsp.opened[1]); return nullptr;}},
    {"fault", "a protection trips while playing: silent for good, macOS keeps running", 45, [] {
        gArguments = {{"baldur-audio", 2}}; at(42000, [] {server.start();});
        at(60000, [] {sim_chips_trouble(1, 1u << 11);}); at(60070, [] {watch.faulted = true;}); at(62000, [] {sim_chips_trouble(1, 0);});
        at(65000, [] {server.stop();}); at(66000, [] {server.start();});
    }, [](const Result &) -> const char * {
        EXPECT(a->broken && watch.opened == 2 && sim_chip_reset(0) && sim_chip_reset(1) && a->starts == 2 && a->dry && a->running); return nullptr;}},
    {"glitch", "an event that was over before the status was read counts too", 30, [] {
        gArguments = {{"baldur-audio", 2}}; at(42000, [] {server.start();}); at(60000, [] {sim_chips_latched(0, 1u << 3);}); at(60070, [] {watch.faulted = true;});
    }, [](const Result &) -> const char * {EXPECT(a->broken && sim_chip_reset(0) && sim_chip_reset(1)); return nullptr;}},
    {"busdead", "the amplifiers' bus hangs for good while playing", 30, [] {
        gArguments = {{"baldur-audio", 2}}; at(42000, [] {server.start();}); at(60000, [] {sim_chips_bus(1000000, 60000);}); at(60190, [] {watch.faulted = true;});
    }, [](const Result &) -> const char * {EXPECT(a->broken && sim_chip_reset(0) && sim_chip_reset(1)); return nullptr;}},
    {"onebad", "a single failed transfer changes nothing", 30, [] {
        gArguments = {{"baldur-audio", 2}}; at(42000, [] {server.start();}); at(60000, [] {sim_chips_bus(1, 60000);});
    }, [](const Result &) -> const char * {EXPECT(!a->broken && watch.opened == 2 && sim_chip_audible(0)); return nullptr;}},
    {"stall", "the DSP plays nothing for a second: muted, then on again", 40, [] {
        gArguments = {{"baldur-audio", 2}}; at(42000, [] {server.start();}); at(60000, [] {dsp.stuck = true;}); at(61000, [] {dsp.stuck = false;});
    }, [](const Result &) -> const char * {EXPECT(a->stalls >= 1 && a->stalls < 3 && watch.opened == 4 && sim_chip_audible(0) && sim_chip_audible(1)); return nullptr;}},
    {"stuck", "the DSP never plays again: three tries, then without amplifiers", 60, [] {
        gArguments = {{"baldur-audio", 2}}; at(42000, [] {server.start();}); at(60000, [] {dsp.stuck = true;});
    }, [](const Result &) -> const char * {EXPECT(a->stalls == 3 && watch.opened == 2 && !sim_chip_powered(0)); return nullptr;}},
    {"noclock", "the I2S clock vanishes", 40, [] {
        gArguments = {{"baldur-audio", 2}}; at(42000, [] {server.start();}); at(60000, [] {dsp.clockLost = true;}); at(60900, [] {dsp.clockLost = false;});
    }, [](const Result &) -> const char * {EXPECT(a->stalls == 1 && !a->broken && watch.opened == 4 && sim_chip_audible(0)); return nullptr;}},
    {"crash", "the DSP crashes while playing", 40, [] {
        gArguments = {{"baldur-audio", 2}}; at(42000, [] {server.start();}); at(60000, [] {dsp.crash();}); at(60100, [] {watch.faulted = true;});
        at(65000, [] {server.stop();}); at(66000, [] {server.start();});
    }, [](const Result &r) -> const char * {EXPECT(r.done && sim_chip_reset(0) && sim_chip_reset(1)); return nullptr;}},
    {"refused", "the DSP refuses the graph", 40, [] {
        gArguments = {{"baldur-audio", 2}}; dsp.refuse = WAR_OP_SET_CFG; at(42000, [] {server.start();});
    }, [](const Result &) -> const char * {EXPECT(!watch.opened && !server.device && native_audio_stats[0] == -AuGraphs); return nullptr;}},
    {"deaf", "the DSP stops answering while idle, then a sound starts", 60, [] {
        gArguments = {{"baldur-audio", 2}}; at(60000, [] {dsp.deaf = true;}); at(61000, [] {server.start();}); at(80000, [] {dsp.deaf = false;});
    }, [](const Result &) -> const char * {EXPECT(!sim_chip_powered(0)); return nullptr;}},
    {"lost", "answers get lost", 40, [] {
        gArguments = {{"baldur-audio", 2}}; at(42000, [] {server.start();}); for (uint64_t t = 60000; t < 66000; t += 700) at(t, [] {dsp.loseDone = 2;});
    }, [](const Result &) -> const char * {EXPECT(!a->stalls && watch.opened == 2 && sim_chip_audible(0)); return nullptr;}},
    {"restart", "macOS restarts while playing: muted first, then into reset", 30, [] {
        gArguments = {{"baldur-audio", 2}}; at(42000, [] {server.start();}); at(60000, [] {other.start([] {
            (void)gPower(nullptr, nullptr, kIOMessageSystemWillRestart, nullptr, nullptr, 0);
            if (gTicks > 60300 * kMs) wrong("shutdown takes too long");
            watch.faulted = true;
        });});
    }, [](const Result &) -> const char * {EXPECT(sim_chip_reset(0) && sim_chip_reset(1)); return nullptr;}},
    {"drift", "the DSP's clock is 0.05 % slow for five minutes", 330, [] {
        gArguments = {{"baldur-audio", 2}}; dsp.slower = 1.0005; at(42000, [] {server.start();});
    }, [](const Result &) -> const char * {EXPECT(native_audio_sync[0] >= 3 && !a->stalls && watch.opened == 2 && sim_chip_audible(0)); return nullptr;}},
    {"late", "the audio server misses half a second now and then", 60, [] {
        gArguments = {{"baldur-audio", 2}}; at(42000, [] {server.start();});
        for (uint64_t t = 60000; t < 90000; t += 5000) {at(t, [] {server.absent = true;}); at(t + 500, [] {server.absent = false;});}
    }, [](const Result &) -> const char * {EXPECT(!a->stalls && watch.opened == 2 && a->page->late_drops > 0); return nullptr;}},
};

static pid_t begin(const std::function<int()> &f, unsigned seconds)
{
    fflush(stdout);
    const pid_t p = fork();
    if (!p) {
        alarm(seconds);
        const int r = f();
        fflush(stdout);
        _exit(r);
    }
    return p;
}
static int finish(pid_t p)
{
    int s = 0;
    waitpid(p, &s, 0);
    if (WIFSIGNALED(s)) printf("    died of signal %d%s\n", WTERMSIG(s), WTERMSIG(s) == SIGALRM ? " (hangs)" : "");
    return WIFEXITED(s) ? WEXITSTATUS(s) : 99;
}

// Random trouble. Whatever happens, the rules hold; and if nothing was done to the amplifiers and the DSP is fine at the end, sound plays.
static int fuzz(uint32_t seed)
{
    gSeed = seed * 2654435761u + 12345;
    gArguments = {{"baldur-audio", 2}};
    server.jitter = 1 + chance() % 12;
    dsp.keepsDone = chance() & 1;
    dsp.slower = 1 + (static_cast<double>(chance() % 401) - 200) * 1e-6;
    static bool harmed;
    const unsigned events = 1 + chance() % 12;
    for (unsigned i = 0; i < events; ++i) {
        const uint64_t t = 41000 + chance() % 45000, length = 1 + chance() % 1500;
        switch (chance() % 12) {
        case 0: case 1: case 2: case 3: at(t, [] {server.start();}); break;
        case 4: case 5: at(t, [] {server.stop();}); break;
        case 6: at(t, [] {dsp.stuck = true;}); at(t + length, [] {dsp.stuck = false;}); break;
        case 7: at(t, [] {dsp.clockLost = true;}); at(t + length, [] {dsp.clockLost = false;}); break;
        case 8: {const int amp = chance() & 1; const unsigned bit = chance() % 16; at(t, [=] {sim_chips_trouble(amp, 1u << bit);}); at(t + length, [=] {sim_chips_trouble(amp, 0);}); break;}
        case 9: {const long n = 1 + chance() % 6; const unsigned us = chance() & 1 ? 300 : 60000; at(t, [=] {sim_chips_bus(n, us);}); break;}
        case 10: at(t, [] {dsp.loseDone += 1 + chance() % 3;}); break;
        case 11: at(t, [] {dsp.deaf = true;}); at(t + length, [] {dsp.deaf = false;}); break;
        }
    }
    at(88000, [] {server.stop();});
    at(89000, [] {harmed = a->broken || a->stalls >= 3 || a->loaded != 3; server.start();});
    const Result r = simulate(52);
    if (gBroken) {printf("    seed %u: %ld rules broken (stalls %u, broken %d)\n", seed, gBroken, a->stalls, a->broken); return 1;}
    if (!harmed && !a->broken && a->stalls < 3 && !sim_chip_audible(0) && gTicks > 0 && a->serving) {printf("    seed %u: silent at the end (why %s)\n", seed, a->why ? a->why : "-"); return 1;}
    return r.compared ? 0 : 2;
}

int main(int argc, char **argv)
{
    FILE *f = argc > 1 ? fopen(argv[1], "rb") : nullptr;
    if (!f) {printf("usage: stream_host aw882xx_acf.bin [scenario | seed]\n"); return 2;}
    gAcfLength = static_cast<uint32_t>(fread(gAcf, 1, sizeof gAcf, f));
    fclose(f);
    int failed = 0;
    if (argc > 2 && atoi(argv[2])) {gVerbose = true; return fuzz(static_cast<uint32_t>(atoi(argv[2])));}
    for (const Scenario &s : scenarios) {
        if (argc > 2 && strcmp(argv[2], s.name)) continue;
        printf("%-8s %s\n", s.name, s.what);
        failed += finish(begin([&] {
            gVerbose = argc > 2;
            s.prepare();
            const Result r = simulate(s.seconds);
            const char *missing = s.expect(r);
            if (missing) printf("    FAILED: %s\n", missing);
            printf("    %s: %llu samples compared, %llu silent ones, %ld rules broken, %ld log lines\n", missing || gBroken ? "FAILED" : "ok", r.compared, r.silent, gBroken, gLines);
            return missing || gBroken ? 1 : 0;
        }, 120)) != 0;
    }
    if (argc > 2) return failed;
    int sound = 0, bad = 0;
    const char *asked = getenv("RUNS");
    const uint32_t runs = asked ? static_cast<uint32_t>(atoi(asked)) : 600;
    for (uint32_t seed = 1; seed <= runs;) {
        pid_t p[8];
        unsigned n = 0;
        for (; n < 8 && seed <= runs; ++n, ++seed) p[n] = begin([seed] {return fuzz(seed);}, 300);
        while (n) {
            const int r = finish(p[--n]);
            sound += r == 0;
            bad += r != 0 && r != 2;
        }
    }
    printf("random   %u runs: sound in %d, wrong %d\n", runs, sound, bad);
    printf(failed || bad ? "FAILED\n" : "ok\n");
    return failed || bad;
}

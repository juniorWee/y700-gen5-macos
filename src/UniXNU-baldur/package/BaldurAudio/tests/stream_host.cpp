// SPDX-License-Identifier: BSD-2-Clause-Patent
// The whole sound path on the host, in virtual time: the audio server (a model) calls the real plug-in, the plug-in writes into the ring of
// the real driver thread (BaldurAudio.cpp), which talks GLINK and AudioReach to a simulated DSP and I2C to the chip model.
//
//   stream_host aw882xx_acf.bin            the scenarios below, then random trouble
//   stream_host aw882xx_acf.bin NAME       one scenario with the driver's log (a number: that random run; monitor NUMBER: one with a monitor)
//
// Checked in every 0.1 ms: an amplifier is only powered while the I2S clock runs; it becomes audible only while zeros play and more zeros
// are queued; it is inaudible before the clock stops; both open and close together; the status is read at least every 100 ms (185 when
// transfers hang); after a fault nothing is powered again. Afterwards: every sample the DSP played is exactly the one the audio server mixed for that moment
// (through the driver's filter), none lost, doubled or shifted.
//
// The microphones run beside it: BaldurAudioMic.cpp's thread, the codec and its bus (stream_codec.c), a room with a known sound, and a program
// that records through the plug-in. Checked: what it hears is that sound, in step and without a gap; no converter runs when nobody records;
// nothing recorded is left behind; no LPASS register is touched without its clock.
//
// And a monitor on the USB-C connector with BaldurAudioDp.cpp's thread: stream_screen.h.
#include "mock_kernel.h"
#include "stream_sim.h"
#include <deque>
#include <dispatch/dispatch.h>
#include <functional>
#include <math.h>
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

// The driver's switches.
sysctl_oid_list sysctl__debug_children;
void sysctl_register_oid(sysctl_oid *) {}
int sysctl_io_number(sysctl_req *request, long long now, size_t, void *value, int *changed)
{
    request->out = now;
    *changed = request->newptr;
    if (request->newptr) *static_cast<uint32_t *>(value) = static_cast<uint32_t>(request->value);
    return 0;
}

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

// ---- the room -----------------------------------------------------------------------------------------------------------------------

alignas(16384) uint8_t gCaptured[BA_MIC_DMA_BYTES];

// What each microphone hears at a moment: a triangle of 877 and one of 1201 Hz, a quarter of full scale. The moment in frames of the time line.
double room(double t, int channel)
{
    double x = t * (channel ? 1201 : 877) / 48000;
    x -= floor(x);
    return 0.25 * (x < 0.5 ? 4 * x - 1 : 3 - 4 * x);
}

// ---- the DSP ------------------------------------------------------------------------------------------------------------------------

void screenReceive(uint32_t token, uint32_t op, const uint8_t *d, uint32_t bytes);      // stream_screen.h
void screenCrash();

struct Dsp {
    struct Write {uint32_t offset, token; Period p; bool known;};
    bool booting, up, linked, crashed, deaf, lossy, stuck, clockLost, clockVote, keepsDone;
    bool opened[4], prepared[4], running[4];    // 0 speaker, 1 stream, 2 microphones, 3 capture stream
    uint32_t configured, refuse, mapped, loseDone;
    uint64_t readyAt, frameworkAt, nextAt;
    double slower = 1;
    // Capture.
    struct Read {uint32_t offset, token;};
    std::deque<Read> reads;
    uint32_t micConfigured, micMapped, micRefuse, loseRead, filled, micLost, votes;
    double micAt, micSlower = 1;
    bool stopAsked[4], micRefused, macroClock, micStuck, keepsReads, micSilent;
    QcomSmem sm; QcomSmemPartition part; QcomSmp2p state; QcomGlink g; QcomGlinkChannel *c;
    uint8_t store[24 * 1024];
    bool meagre;                                // it grants no larger buffer than the 512 bytes it offers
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
        if (port == 0x2003) {screenReceive(token, op, d, bytes); return;}
        auto names = [&](uint32_t v) {for (uint32_t i = 0; i + 4 <= bytes; i += 4) if (le(d + i) == v) return true; return false;};
        const int graph = names(WAR_SG_SPEAKER) ? 0 : names(WAR_SG_MIC) ? 2 : names(WAR_SG_CAPTURE) ? 3 : 1;
        const bool mic = port == 0x2002 || names(WAR_CLK_TX_CORE_MCLK);
        if (deaf) {lossy = true; if (op == WAR_OP_GRAPH_STOP) stopAsked[graph] = true; return;}
        if (mic && op == WAR_OP_GRAPH_STOP) stopAsked[graph] = true;
        if (mic && micRefuse == op) {
            micRefused = true;
            if (op == WAR_OP_PRM_REQUEST) answer(token, port, WAR_OP_PRM_REQUEST_DONE, {0, 5});
            else answer(token, port, WGPR_OP_BASIC_RESULT, {op, 5});
            return;
        }
        if (mic && graph < 2 && (op == WAR_OP_GRAPH_OPEN || (op >= WAR_OP_GRAPH_PREPARE && op <= WAR_OP_GRAPH_CLOSE))) wrong("the microphones touch the speakers' graph");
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
            else if (mic) {macroClock = true; if (!names(19200000)) wrong("the macros' clock is not 19.2 MHz");}
            else ++votes;
            answer(token, port, WAR_OP_PRM_REQUEST_DONE, {0, 0});
            return;
        case WAR_OP_PRM_RELEASE:
            if (mic) {
                macroClock = false;
                if (!sim_codec_reset() || !sim_codec_clean()) wrong("the macros' clock goes before the codec is off");
            } else if (names(WAR_CLK_PRI_MI2S_IBIT)) clockVote = false;
            else if (votes) --votes;
            else wrong("given back what was never given");
            answer(token, port, WAR_OP_PRM_RELEASE_DONE, {0, 0});
            return;
        case WAR_OP_GRAPH_OPEN:
            if (graph >= 2 && opened[graph]) status = 3; else stopAsked[graph] = false;
            opened[graph] = true;
            break;
        case WAR_OP_SET_CFG: ++(mic ? micConfigured : configured); break;
        case WAR_OP_MEM_MAP:
            if (mic) {
                if (le(d + 8) != static_cast<uint32_t>(BA_MIC_DMA_PA) || le(d + 12) != BA_DSP_STREAM || le(d + 16) != BA_MIC_DMA_BYTES || micMapped) wrong("other memory mapped for the microphones");
                micMapped = 0x5a5a0002;
                answer(token, port, WAR_OP_MEM_MAP_DONE, {micMapped});
                return;
            }
            if (le(d + 8) != static_cast<uint32_t>(BA_DMA_PA) || le(d + 12) != BA_DSP_STREAM || le(d + 16) != BA_DMA_BYTES) wrong("other memory mapped");
            mapped = 0x5a5a0001;
            answer(token, port, WAR_OP_MEM_MAP_DONE, {mapped});
            return;
        case WAR_OP_GRAPH_PREPARE:
            if (graph >= 2 ? !opened[graph] || micConfigured < static_cast<uint32_t>(graph - 1) : !opened[0] || !opened[1] || configured < 3) status = 3;
            else prepared[graph] = true;
            break;
        case WAR_OP_GRAPH_START:
            if (!prepared[graph]) status = 3;
            else running[graph] = true;
            if (graph >= 2) {micAt = static_cast<double>(gTicks); filled = 0; break;}
            nextAt = gTicks + 4 * kMs;
            break;
        case WAR_OP_GRAPH_STOP:
            if (graph == 0 && running[0])
                for (int i = 0; i < 2; ++i) if (!sim_chip_idle(i)) wrong("the clock stops under a powered amplifier", i);
            if (graph == 3) giveBack();
            if (graph >= 2) {running[graph] = prepared[graph] = false; break;}
            if (keepsDone) for (const Write &w : queue) done(w);        // some firmware hands them back
            if (graph == 1) queue.clear();
            running[graph] = prepared[graph] = false;
            break;
        case WAR_OP_GRAPH_CLOSE:
            if (graph >= 2 && running[graph] && !stopAsked[graph]) wrong("a running graph is closed", graph);
            if (graph == 3) giveBack();
            if (graph == 2) micConfigured = 0;
            if (graph >= 2) running[graph] = prepared[graph] = false;
            opened[graph] = false;
            break;
        case WAR_OP_READ: {
            const Read q = {le(d) - static_cast<uint32_t>(BA_MIC_DMA_PA), token};
            if (le(d + 4) != BA_DSP_STREAM || le(d + 8) != micMapped || le(d + 12) != 7680 || q.offset % 7680 || q.offset + 7680 > BA_MIC_DMA_BYTES || !running[3])
                wrong("an empty buffer that is none", static_cast<int>(q.offset));
            for (const Read &other : reads) if (other.offset == q.offset) wrong("a buffer the DSP still has is queued again");
            reads.push_back(q);
            if (reads.size() > 8) wrong("more than 8 empty buffers queued");
            return;
        }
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
    void giveBack()                                                         // when the graph stops; the last one may be half full
    {
        if (keepsReads) for (const Read &q : reads) answer(q.token, 0x2002, WAR_OP_READ_DONE, {0, static_cast<uint32_t>(BA_MIC_DMA_PA) + q.offset, 1, micMapped, 0, 0, 0, 0});
        reads.clear();
        filled = 0;
    }
    void capture()                                                          // 10 ms at a time, as a low-latency container works
    {
        while (running[2] && running[3] && !micStuck && static_cast<double>(gTicks) >= micAt + 480 * 500 * micSlower) {
            const bool hears[2] = {sim_codec_hears(0) != 0, sim_codec_hears(1) != 0};
            if (reads.empty()) micLost += 480;
            else {
                int16_t *to = reinterpret_cast<int16_t *>(gCaptured + reads.front().offset) + 2 * filled;
                for (int i = 0; i < 480; ++i)
                    for (int ch = 0; ch < 2; ++ch) {
                        const double t = (micAt + i * 500 * micSlower - static_cast<double>(a->anchor)) / 500;
                        to[2 * i + ch] = static_cast<int16_t>(!hears[ch] || micSilent ? 0 : lrint(room(t, ch) * 32767 + (ch ? -300 : 600)));
                    }
                if ((filled += 480) == 1920) {
                    const Read q = reads.front();
                    reads.pop_front();
                    filled = 0;
                    if (loseRead) --loseRead;
                    else answer(q.token, 0x2002, WAR_OP_READ_DONE, {0, static_cast<uint32_t>(BA_MIC_DMA_PA) + q.offset, 1, micMapped, 7680, 0, 0, 0});
                }
            }
            micAt += 480 * 500 * micSlower;
        }
        if (micStuck) micAt = static_cast<double>(gTicks);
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
        // As the real one: small buffers from the start, a larger one when it is asked.
        if (a->channel && a->channel->intent_asked && c->intent_count == 20 && !meagre) {c->intent_size = 1024; c->intent_count = 21;}
        (void)qcom_glink_poll(&g);
        play();
        capture();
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
        running[0] = running[1] = running[2] = running[3] = false;
        screenCrash();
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
    uint32_t jitter = 1, cycles, lost, erased;  // ms at most; samples that came after their period was sent; that the driver threw away
    uint64_t began;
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
        began = gTicks;
        if (gVerbose) printf("    [%9.1f] -- a program plays (ring %lld)\n", gTicks / double(kMs), static_cast<long long>(a->page->out_consumed));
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
        if (gVerbose) printf("    [%9.1f] -- it stops\n", gTicks / double(kMs));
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
            if (sim_hal_mic() != 0 && !sim_mic().ready && !sim_mic().dead) wrong("microphones listed that are not there");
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

// A run that ends clears the whole ring. What a program that starts again in just that tenth of a second has already written, a third of a
// second ahead, goes with it. The driver did that before it had microphones: with baldur_sensors_pace at 4 ms the old one fails the same
// way ("played 0, should be 9371"); at 250 ms the next run begins so late that nobody compares those samples. The microphones make the
// thread look as often. So these samples count as silence here, but only when the program began in the last 0.2 s of the old run: what is
// cleared after a fault or a crash is compared as ever.
struct Cleaning {
    uint64_t taken;
    bool on;
    void step()
    {
        if (!a || !a->page) return;
        const uint64_t now = a->page->out_consumed;
        if (now == kCleaning) {on = true; return;}
        if (on && server.playing && gTicks - server.began < 200 * kMs) for (size_t t = 2 * taken; t < server.mixed.size(); ++t) if (server.mixed[t]) {server.mixed[t] = 0; ++server.erased;}
        on = false;
        if (now != kNobody) taken = now;
    }
} cleaning;

// ---- a program that records ----------------------------------------------------------------------------------------------------------

struct Recorder {
    bool wanted, running, troubled, locked;     // troubled: something was done to the chain, gaps are allowed
    double next;
    uint64_t wakeAt, startedAt, endedAt, soundAt;
    uint32_t cycles, blocks, gaps, jumps, recordings;
    uint32_t jitter = 1;
    double delay, least = 1e9, most = -1e9, worst;
    static constexpr unsigned kFrames = 512;

    void start() {wanted = true;}
    void stop()
    {
        wanted = false;
        if (!running) return;
        running = false;
        endedAt = gTicks;
        (void)sim_hal_mic_stop();
    }
    void begin()
    {
        if (sim_hal_mic_start()) {wrong("the plug-in does not start the microphones"); return;}
        sim_hal_mic_level(0.25f, 0);            // 0 dB: what the converters gave
        running = true;
        ++recordings;
        startedAt = wakeAt = gTicks;
        soundAt = 0;
        locked = false;
        double s = 0; uint64_t h = 0, seed = 0;
        sim_hal_mic_time(&s, &h, &seed);
        next = floor(s + static_cast<double>(gTicks - h) / 500.0);
    }
    static double error(const float *x, double t, double late)
    {
        double sum = 0;
        for (unsigned i = 0; i < kFrames; i += 5) sum += fabs(x[2 * i] - room(t + i - late, 0)) + fabs(x[2 * i + 1] - room(t + i - late, 1));
        return sum / (2 * ((kFrames + 4) / 5));
    }
    void hear(const float *x, double t)
    {
        unsigned silent = 0;
        for (unsigned i = 0; i < kFrames; ++i) silent += x[2 * i] == 0 && x[2 * i + 1] == 0;
        if (!soundAt) {
            if (silent != kFrames) soundAt = gTicks;
            return;
        }
        if (gTicks - soundAt < 40 * kMs) return;    // it fades in
        ++blocks;
        double best = 1e9, at = 0;
        const double from = locked ? delay - 4 : -200, to = locked ? delay + 4 : 700;
        for (double late = from; late <= to; late += 0.5) {
            const double e = error(x, t, late);
            if (e < best) {best = e; at = late;}
        }
        if (best > 0.01) {                      // of 0.25
            ++gaps;
            if (!troubled && gaps <= 3) printf("    recording %u at %.1f ms: %u silent frames, error %.4f at %.1f\n", recordings, gTicks / double(kMs), silent, best, at);
            if (!troubled) wrong("the recording is not what the room sounded like");
            locked = false;
            return;
        }
        if (best > worst) worst = best;
        if (!locked && delay != 0 && fabs(at - delay) > 200) ++jumps;
        locked = true;
        delay = at;
        if (at < least) least = at;
        if (at > most) most = at;
    }
    void step()
    {
        if (wanted && !running && sim_hal_mic()) begin();
        if (!running || gTicks < wakeAt) return;
        float x[2 * kFrames];
        const double t = next - sim_hal_mic_offset() - kFrames;     // what is that far behind now has to be there
        sim_hal_mic_read(t, kFrames, x);
        hear(x, t);
        ++cycles;
        next += kFrames;
        double s = 0; uint64_t h = 0, seed = 0;
        sim_hal_mic_time(&s, &h, &seed);
        wakeAt = static_cast<uint64_t>(static_cast<double>(h) + (next - s) * 500.0) + chance() % (jitter * kMs);
    }
} recorder;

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
        microphones();
    }
    // The converters run for a recording and up to a second after it (longer only when the DSP does not answer), at the start for the test.
    uint64_t heardUntil;
    bool testing;
    void microphones()
    {
        if (recorder.running || testing) {heardUntil = gTicks; return;}
        if (!heardUntil || gTicks - heardUntil < (recorder.troubled ? 5000 : 700) * kMs) {
            if (!heardUntil && sim_codec_live()) {wrong("the microphones run before anybody records"); heardUntil = gTicks;}
            return;
        }
        if (dsp.crashed && sim_codec_reset()) return;
        if (sim_codec_live() || !sim_codec_reset() || ((dsp.running[2] || dsp.running[3]) && !dsp.micRefused && !dsp.lossy)) {wrong("the microphones run and nobody records"); heardUntil = gTicks;}
        else if (dsp.macroClock && !dsp.micRefused && !dsp.lossy) {wrong("the macros' clock stays on"); heardUntil = gTicks;}
        else if (!sim_codec_clean()) {wrong("the codec's bus is not put back"); heardUntil = gTicks;}
        else if (gTicks % kMs == 0 && !sim_mic_ring_silent()) {wrong("the ring still holds the recording"); heardUntil = gTicks;}
        else if (gTicks % kMs == 0) for (uint32_t i = 0; i < 61440; i += 4) if (word(gCaptured, i)) {wrong("the DSP's buffers still hold the recording"); heardUntil = gTicks; break;}
    }
} watch;

// Another thread of the kernel (the one that tells drivers of a shutdown). It runs when the simulation lets it and sleeps in virtual time.
struct Other {
    pthread_t thread;
    dispatch_semaphore_t go, back;
    std::function<void()> body;
    uint64_t wakeAt, debt;
    const bool *event;                          // wakes earlier when it becomes true
    bool alive;
    static Other *current;                      // null: the driver's main thread runs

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
        if (!alive || (gTicks < wakeAt && !(event && *event))) return;
        event = nullptr;
        current = this;
        dispatch_semaphore_signal(go);
        dispatch_semaphore_wait(back, DISPATCH_TIME_FOREVER);
        current = nullptr;
    }
    void sleep(uint64_t ticks, const bool *until = nullptr)
    {
        wakeAt = gTicks + ticks;
        event = until;
        dispatch_semaphore_signal(back);
        dispatch_semaphore_wait(go, DISPATCH_TIME_FOREVER);
    }
} other, second, third;                         // the shutdown's thread, the microphones' and the monitor's (or only the latter)
Other *Other::current;

#include "stream_screen.h"

void step()
{
    if (gInStep) return;
    gInStep = true;
    dsp.step();
    cleaning.step();
    server.step();
    recorder.step();
    screen.play();
    screen.step();
    if (server.loaded) sim_hal_timer();
    other.step();
    second.step();
    third.step();
    screen.cable.step();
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
    if (Other::current) {
        if (!*static_cast<bool *>(event) && gTicks < until) Other::current->sleep(until - gTicks, static_cast<bool *>(event));
        l->held = 1;
        return 0;
    }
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
kern_return_t kernel_thread_start(thread_continue_t f, void *, thread_t *)
{
    if (gThreads++) (second.alive ? third : second).start([f] {f(nullptr, 0);}); else gThread = f;
    return KERN_SUCCESS;
}
IONotifier *registerPrioritySleepWakeInterest(IOReturn (*f)(void *, void *, UInt32, IOService *, void *, vm_size_t), void *, void *) {gPower = f; return nullptr;}

extern "C" {
void IOSleep(unsigned ms)
{
    const uint64_t ticks = ms * kMs + chance() % (kMs / 2);
    if (Other::current) Other::current->sleep(ticks); else passTo(gTicks + ticks);
}
void IODelay(unsigned us)
{
    if (!Other::current) {passTo(gTicks + us * 24); return;}
    if ((Other::current->debt += us * 24) < kStep) return;              // the other threads run in steps of 0.1 ms
    const uint64_t ticks = Other::current->debt;
    Other::current->debt = 0;
    Other::current->sleep(ticks);
}
void IOLog(const char *format, ...)
{
    ++gLines;
    if (!gVerbose) return;
    printf("    [%9.1f] ", gTicks / double(kMs));
    va_list v; va_start(v, format); vprintf(format, v); va_end(v);
}
uint64_t sim_ticks(void) {return gTicks;}
void sim_dp_piece(uint32_t token, uint64_t first, uint32_t frames, int begins, int run, uint64_t written)
{
    if (token != screen.pieces.size()) wrong("the monitor's pieces do not follow", static_cast<int>(token));
    screen.pieces.resize(token + 1);
    screen.pieces[token] = {first, written, frames, begins != 0, run};
}
void sim_wrong(const char *what, int i) {wrong(what, i);}
int sim_lpass_clocked(void) {return dsp.up && !dsp.crashed && dsp.votes == 2 && dsp.macroClock;}
int sim_pin(unsigned pin, unsigned function, unsigned pull, unsigned milliamps, int out)
{
    if (pin == BA_PIN_CODEC_RESET) return sim_codec_pin(function, pull, milliamps, out);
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
        {BA_IPCC_PA, 0x1000, gIpcc}, {BA_DMA_PA, BA_DMA_BYTES, gSamples}, {BA_SMMU_PA, BA_SMMU_BYTES, gSmmu}, {BA_MIC_DMA_PA, BA_MIC_DMA_BYTES, gCaptured}};
    for (const auto &k : known) if (k.pa == pa && k.bytes == bytes) return reinterpret_cast<volatile uint32_t *>(k.at);
    if (void *at = sim_codec_map(pa, bytes)) return static_cast<volatile uint32_t *>(at);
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

struct Result {uint64_t compared, silent, monitor; bool done;};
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
    if (a && a->page) {r.compared = compare(&r.silent); r.monitor = screen.compare();}
    gBroken += sim_chip_broken();
    return r;
}

// macOS sleeps for a second. all: nothing may be left at the DSP by then.
static unsigned gRested;
static void rest(bool all)
{
    static bool everything;
    everything = all;
    other.start([] {
        const uint64_t since = gTicks;
        (void)gPower(nullptr, nullptr, kIOMessageSystemWillSleep, nullptr, nullptr, 0);
        if (gTicks - since > 900 * kMs) wrong("going to sleep takes too long");
        const bool held = dsp.votes || dsp.clockVote || dsp.macroClock || dsp.opened[0] || dsp.opened[1] || dsp.opened[2] || dsp.opened[3];
        if (everything && held) wrong("the DSP holds something for us while macOS sleeps");
        gRested += !held;
        IOSleep(1000);
        (void)gPower(nullptr, nullptr, kIOMessageSystemHasPoweredOn, nullptr, nullptr, 0);
    });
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
    {"dozes", "macOS goes to sleep just when a sound starts, at any moment of that: nothing is given up, and it plays afterwards", 160, [] {
        gArguments = {{"baldur-audio", 2}};
        for (uint64_t n = 0; n < 9; ++n) {
            at(42000 + 12000 * n, [] {server.start();});
            at(42020 + 12040 * n, [] {other.start([] {
                (void)gPower(nullptr, nullptr, kIOMessageSystemWillSleep, nullptr, nullptr, 0);
                if (sim_chip_audible(0) || sim_chip_audible(1)) wrong("an amplifier is on while macOS sleeps");
                IOSleep(1000);
                (void)gPower(nullptr, nullptr, kIOMessageSystemHasPoweredOn, nullptr, nullptr, 0);
            });});
            if (n < 8) at(45000 + 12000 * n, [] {server.stop();});
        }
    }, [](const Result &) -> const char * {EXPECT(!a->broken && !a->stalls && !a->dry && sim_chip_audible(0) && sim_chip_audible(1)); return nullptr;}},
    {"rests", "macOS sleeps with sound and microphones in use, at any moment: the DSP holds nothing for us meanwhile, both work afterwards", 170, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-mic", 2}, {"baldur-audio-rest", 1}}; recorder.troubled = true;
        for (uint64_t n = 0; n < 9; ++n) {
            at(45000 + 12000 * n, [] {server.start(); recorder.start();});
            at(45020 + 12040 * n, [] {rest(true);});
            if (n < 8) at(50000 + 12000 * n, [] {server.stop(); recorder.stop();});
        }
    }, [](const Result &r) -> const char * {
        EXPECT(gRested == 9 && !a->broken && !a->stalls && !a->dry && r.compared && sim_chip_audible(0) && sim_chip_audible(1) && dsp.votes == 2 && dsp.clockVote);
        EXPECT(!sim_mic().faults && sim_mic().up && recorder.blocks > 1000); return nullptr;}},
    {"probed", "macOS sleeps while the microphones are being tried at the start: their clocks stay until that is over", 60, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-mic", 2}, {"baldur-mic-test", 5}, {"baldur-audio-rest", 1}};
        watch.testing = true; at(50000, [] {watch.testing = false;}); at(42500, [] {rest(false);}); at(52000, [] {rest(true);});
        at(60000, [] {server.start(); recorder.start();});
    }, [](const Result &r) -> const char * {
        EXPECT(gRested == 1 && r.compared && !a->stalls && sim_mic().ready && sim_mic().runs == 2 && sim_mic().up && !recorder.gaps); return nullptr;}},
    {"nomics", "without microphones the DSP rests, too; with the switch at 0 it keeps everything", 60, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-mic", 0}, {"baldur-audio-rest", 1}};
        at(45000, [] {rest(true);}); at(50000, [] {server.start();});
    }, [](const Result &r) -> const char * {EXPECT(gRested == 1 && r.compared && !a->stalls && sim_chip_audible(0)); return nullptr;}},
    {"kept", "with the switch at 0 the DSP keeps graphs and clocks through a sleep", 60, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-mic", 2}}; at(45000, [] {rest(false);}); at(50000, [] {server.start();});
    }, [](const Result &r) -> const char * {EXPECT(!gRested && r.compared && !a->stalls); return nullptr;}},
    {"barred", "after a sleep the DSP refuses the clocks: the microphones stay off instead of touching a block without a clock; after the next sleep they are back", 90, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-mic", 2}, {"baldur-audio-rest", 1}};
        at(45000, [] {rest(true);}); at(45700, [] {dsp.refuse = WAR_OP_PRM_REQUEST;}); at(47000, [] {dsp.refuse = 0; recorder.troubled = true; recorder.start();});
        at(55000, [] {if (sim_mic().up || sim_mic().runs) wrong("the microphones start without clocks"); recorder.stop();});
        at(60000, [] {rest(true);}); at(70000, [] {recorder.troubled = false; recorder.start();});
    }, [](const Result &) -> const char * {EXPECT(gRested == 2 && sim_mic().up && sim_mic().runs == 1 && dsp.votes == 2); return nullptr;}},
    {"drift", "the DSP's clock is 0.05 % slow for five minutes", 330, [] {
        gArguments = {{"baldur-audio", 2}}; dsp.slower = 1.0005; at(42000, [] {server.start();});
    }, [](const Result &) -> const char * {EXPECT(native_audio_sync[0] >= 3 && !a->stalls && watch.opened == 2 && sim_chip_audible(0)); return nullptr;}},
    {"late", "the audio server misses half a second now and then", 60, [] {
        gArguments = {{"baldur-audio", 2}}; at(42000, [] {server.start();});
        for (uint64_t t = 60000; t < 90000; t += 5000) {at(t, [] {server.absent = true;}); at(t + 500, [] {server.absent = false;});}
    }, [](const Result &) -> const char * {EXPECT(!a->stalls && watch.opened == 2 && a->page->late_drops > 0); return nullptr;}},

    {"again", "a program starts again just while the stream is being stopped", 40, [] {
        gArguments = {{"baldur-audio", 2}}; at(42000, [] {server.start();}); at(62000, [] {server.stop();}); at(67050, [] {server.start();});
    }, [](const Result &r) -> const char * {
        printf("    thrown away: %.0f ms of its beginning\n", server.erased / 96.0);
        EXPECT(r.compared && a->starts == 2 && !a->stalls && sim_chip_audible(0)); return nullptr;}},

    // ---- the microphones ----
    {"micoff", "baldur-mic=0: nothing at all of it, also when a program would record", 25, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-mic", 0}}; at(42000, [] {server.start(); recorder.start();});
    }, [](const Result &r) -> const char * {
        EXPECT(r.compared && !sim_mic().exists && gThreads == 1 && !sim_hal_mic() && !recorder.running && sim_codec_reset() && !sim_codec.rails && !a->page->in_channels); return nullptr;}},
    {"miclook", "baldur-mic=1: looks, changes nothing", 25, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-mic", 1}}; at(42000, [] {server.start(); recorder.start();});
    }, [](const Result &r) -> const char * {
        EXPECT(r.compared && sim_mic().exists && gThreads == 1 && !sim_hal_mic() && sim_codec_reset() && !sim_codec.rails && !a->page->in_channels && !dsp.macroClock); return nullptr;}},
    {"micidle", "baldur-mic=2, nobody records: the codec is found, no converter ever runs", 25, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-mic", 2}}; at(42000, [] {server.start();});
    }, [](const Result &r) -> const char * {
        EXPECT(r.compared && sim_mic().ready && sim_hal_mic() && !sim_mic().runs && !dsp.opened[2] && !dsp.micMapped && !server.lost && !a->page->out_late); return nullptr;}},
    {"record", "a program records for 20 s, pauses, records again; nothing else plays", 60, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-mic", 2}}; sim_codec.second = 1;
        at(45000, [] {recorder.start();}); at(65000, [] {recorder.stop();}); at(70000, [] {recorder.start();}); at(80000, [] {recorder.stop();});
    }, [](const Result &) -> const char * {
        EXPECT(sim_mic().runs == 2 && recorder.recordings == 2 && recorder.blocks > 2600 && !recorder.gaps && !recorder.jumps && !sim_hal_mic_misses());
        EXPECT(!sim_mic().faults && !sim_mic().up && !dsp.opened[2] && !watch.opened && recorder.least > -100 && recorder.most < 200); return nullptr;}},
    {"call", "a video call: recording and playing at once, each starts and stops while the other runs", 90, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-mic", 2}}; server.jitter = 4; recorder.jitter = 4;
        at(45000, [] {recorder.start();}); at(50000, [] {server.start();}); at(65000, [] {recorder.stop();}); at(70000, [] {recorder.start();});
        at(80000, [] {server.stop();}); at(95000, [] {server.start();}); at(110000, [] {recorder.stop();});
    }, [](const Result &r) -> const char * {
        EXPECT(r.compared > 2 * 48000 * 20 && a->starts == 2 && !a->stalls && !a->page->out_late && !a->page->out_holes && !server.lost && !native_audio_sync[0]);
        EXPECT(sim_mic().runs == 2 && !recorder.gaps && !recorder.jumps && !sim_hal_mic_misses() && recorder.blocks > 4500); return nullptr;}},
    {"micdry", "without amplifiers (baldur-audio=3)", 40, [] {
        gArguments = {{"baldur-audio", 3}, {"baldur-mic", 2}}; at(45000, [] {recorder.start(); server.start();});
    }, [](const Result &r) -> const char * {EXPECT(r.compared && !recorder.gaps && recorder.blocks > 2000 && !watch.opened); return nullptr;}},
    {"micbus", "the other bus setting (baldur-mic-bus=1)", 40, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-mic", 2}, {"baldur-mic-bus", 1}}; sim_codec.wiring = 1; at(45000, [] {recorder.start();});
    }, [](const Result &) -> const char * {EXPECT(!recorder.gaps && recorder.blocks > 2000); return nullptr;}},
    {"mictest", "baldur-mic-test=5: levels at the start, nothing kept", 40, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-mic", 2}, {"baldur-mic-test", 5}};
        for (uint64_t ms = 40000; ms < 80000; ms += 5) at(ms, [] {
            const struct sim_mic s = sim_mic();
            if (!s.ready && s.runs) {watch.testing = s.up; if (!sim_mic_ring_silent()) wrong("the test fills the ring");}
            else watch.testing = false;
        });
        at(60000, [] {recorder.start();});
    }, [](const Result &) -> const char * {EXPECT(sim_mic().runs == 2 && sim_mic().ready && !recorder.gaps && recorder.blocks > 1000); return nullptr;}},
    {"micstop", "baldur-mic-stop=5: up to the decimators, held for two seconds, taken back, no input device", 40, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-mic", 2}, {"baldur-mic-stop", 5}}; watch.testing = true;
        at(50000, [] {watch.testing = false; server.start(); recorder.start();});
    }, [](const Result &r) -> const char * {
        EXPECT(r.compared && !sim_mic().ready && !sim_hal_mic() && !sim_mic().up && sim_codec_reset() && sim_codec_clean() && !dsp.opened[2] && sim_codec.rails == 7); return nullptr;}},
    {"nocodec", "the codec does not answer on its bus: no input device, sound as ever", 40, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-mic", 2}}; sim_codec.absent = 1; at(45000, [] {server.start(); recorder.start();});
    }, [](const Result &r) -> const char * {
        EXPECT(r.compared && !server.lost && !sim_mic().ready && !sim_hal_mic() && !sim_mic().up && sim_codec_reset() && sim_codec_clean()); return nullptr;}},
    {"norail", "a supply is not in the command database", 30, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-mic", 2}}; sim_codec.missingRail = 2; at(45000, [] {server.start(); recorder.start();});
    }, [](const Result &r) -> const char * {EXPECT(r.compared && !sim_hal_mic() && sim_codec_reset() && !dsp.macroClock); return nullptr;}},
    {"held", "the reset line stays low", 30, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-mic", 2}}; sim_codec.held = 1; at(45000, [] {server.start(); recorder.start();});
    }, [](const Result &r) -> const char * {EXPECT(r.compared && !sim_hal_mic() && !dsp.macroClock); return nullptr;}},
    {"nolink", "the bus does not start", 30, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-mic", 2}}; sim_codec.noLink = 1; at(45000, [] {server.start(); recorder.start();});
    }, [](const Result &r) -> const char * {EXPECT(r.compared && !sim_hal_mic() && sim_codec_clean()); return nullptr;}},
    {"stubborn", "a codec register does not change: three tries, then off; the program hears silence", 60, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-mic", 2}}; sim_codec.stubborn = 0x3127; at(45000, [] {server.start(); recorder.troubled = true; recorder.start();});
    }, [](const Result &r) -> const char * {
        EXPECT(r.compared && !server.lost && sim_mic().faults == 3 && !recorder.soundAt && sim_codec_reset() && sim_codec_clean()); return nullptr;}},
    {"noclocks", "the DSP refuses the macros' clock", 30, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-mic", 2}}; dsp.micRefuse = WAR_OP_PRM_REQUEST; at(45000, [] {server.start(); recorder.start();});
    }, [](const Result &r) -> const char * {EXPECT(r.compared && !sim_hal_mic() && sim_codec_reset() && sim_codec_clean()); return nullptr;}},
    {"micrefuse", "the DSP refuses to start the capture graph", 60, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-mic", 2}}; dsp.micRefuse = WAR_OP_GRAPH_START; at(45000, [] {server.start(); recorder.troubled = true; recorder.start();});
    }, [](const Result &r) -> const char * {
        EXPECT(r.compared && !server.lost && sim_mic().faults == 3 && !dsp.opened[2] && !dsp.opened[3] && !dsp.macroClock && sim_codec_reset() && sim_codec_clean()); return nullptr;}},
    {"micstall", "the capture stream stands still for a second: built anew, the sound comes back", 60, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-mic", 2}}; at(45000, [] {server.start(); recorder.start();});
        at(60000, [] {recorder.troubled = true; dsp.micStuck = true;}); at(61000, [] {dsp.micStuck = false;}); at(64000, [] {recorder.troubled = false;});
    }, [](const Result &r) -> const char * {
        EXPECT(r.compared && !server.lost && sim_mic().runs == 2 && recorder.locked && recorder.blocks > 4000 && a->starts == 1); return nullptr;}},
    {"micdead", "it never comes back: three tries, then silence", 60, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-mic", 2}}; at(45000, [] {server.start(); recorder.start();}); at(60000, [] {recorder.troubled = true; dsp.micStuck = true;});
    }, [](const Result &r) -> const char * {EXPECT(r.compared && !server.lost && sim_mic().faults == 3 && sim_codec_reset() && a->starts == 1); return nullptr;}},
    {"miclost", "answers get lost: the buffers are taken all the same", 60, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-mic", 2}}; at(45000, [] {recorder.start();}); for (uint64_t t = 50000; t < 80000; t += 1700) at(t, [] {dsp.loseRead = 1 + chance() % 3;});
    }, [](const Result &) -> const char * {EXPECT(sim_mic().runs == 1 && !recorder.gaps && !recorder.jumps && recorder.blocks > 4000 && sim_mic().early > 10); return nullptr;}},
    {"micbuserr", "an error on the codec's bus while recording: built anew", 60, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-mic", 2}}; at(45000, [] {server.start(); recorder.start();});
        at(60000, [] {recorder.troubled = true; sim_codec.busError = 1;}); at(64000, [] {recorder.troubled = false;});
    }, [](const Result &r) -> const char * {EXPECT(r.compared && !server.lost && sim_mic().runs == 2 && recorder.locked); return nullptr;}},
    {"micgone", "the codec vanishes from the bus while recording", 60, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-mic", 2}}; at(45000, [] {server.start(); recorder.start();}); at(60000, [] {recorder.troubled = true; sim_codec.absent = 1;});
    }, [](const Result &r) -> const char * {EXPECT(r.compared && !server.lost && sim_mic().faults == 3 && sim_codec_reset() && sim_codec_clean() && a->starts == 1); return nullptr;}},
    {"miccrash", "the DSP crashes while both run: no LPASS register is touched any more", 40, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-mic", 2}}; at(45000, [] {server.start(); recorder.start();});
        at(60000, [] {recorder.troubled = true; dsp.crash();}); at(60100, [] {watch.faulted = true;}); at(65000, [] {recorder.stop(); server.stop();}); at(66000, [] {recorder.start(); server.start();});
    }, [](const Result &r) -> const char * {EXPECT(r.done && sim_codec_reset() && sim_chip_reset(0) && sim_mic().dead && !sim_mic().up && !sim_mic().ready && sim_mic_ring_silent()); return nullptr;}},
    {"micdeaf", "the DSP stops answering while recording", 80, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-mic", 2}}; at(45000, [] {recorder.start();}); at(60000, [] {recorder.troubled = true; dsp.deaf = true;}); at(70000, [] {dsp.deaf = false;});
    }, [](const Result &) -> const char * {EXPECT(sim_mic().runs >= 2 && !a->broken); return nullptr;}},
    {"micfault", "an amplifier's protection trips during a call: the recording goes on", 60, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-mic", 2}}; at(45000, [] {server.start(); recorder.start();});
        at(60000, [] {sim_chips_trouble(1, 1u << 11);}); at(60070, [] {watch.faulted = true;});
    }, [](const Result &) -> const char * {EXPECT(a->broken && sim_mic().runs == 1 && !recorder.gaps && !recorder.jumps && recorder.blocks > 4000); return nullptr;}},
    {"micrestart", "macOS restarts during a call: both off in time", 30, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-mic", 2}}; at(45000, [] {server.start(); recorder.start();}); at(60000, [] {recorder.troubled = true; other.start([] {
            (void)gPower(nullptr, nullptr, kIOMessageSystemWillRestart, nullptr, nullptr, 0);
            if (gTicks > 60600 * kMs) wrong("shutdown takes too long");
            if (sim_codec_live()) wrong("the microphones run into the restart");
            watch.faulted = true;
        });}); at(60700, [] {recorder.stop();});
    }, [](const Result &) -> const char * {EXPECT(sim_chip_reset(0) && sim_codec_reset() && !sim_mic().up); return nullptr;}},
    {"micdrift", "the DSP's clock is 0.01 % off for ten minutes, each way: no step, no gap", 1240, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-mic", 2}}; dsp.micSlower = 1.0001; at(45000, [] {recorder.start();});
        at(645000, [] {recorder.stop();}); at(650000, [] {dsp.micSlower = 0.9999; recorder.start();});
    }, [](const Result &) -> const char * {
        EXPECT(!recorder.gaps && !recorder.jumps && !sim_hal_mic_misses() && !a->page->cap_resyncs && recorder.least > -200 && recorder.most < 300); return nullptr;}},
    {"races", "start and stop as fast as programs can", 60, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-mic", 2}}; server.jitter = 5; recorder.jitter = 5;
        for (uint64_t t = 45000, i = 0; t < 80000; t += 20 + chance() % 900, ++i) at(t, [i] {if (i & 1) recorder.stop(); else recorder.start();});
        for (uint64_t t = 45500, i = 0; t < 80000; t += 300 + chance() % 7000, ++i) at(t, [i] {if (i & 1) server.stop(); else server.start();});
        at(81000, [] {recorder.stop(); server.stop();}); at(86000, [] {recorder.start(); server.start();});
    }, [](const Result &r) -> const char * {EXPECT(r.compared && !server.lost && !a->stalls && !sim_mic().faults && recorder.locked && sim_chip_audible(0)); return nullptr;}},

    // ---- a monitor on the USB-C connector ----
    {"dpoff", "without baldur-dp-audio: nothing at all of it, also with a monitor plugged in", 30, [] {
        gArguments = {{"baldur-audio", 2}}; at(44000, [] {screen.plug();}); at(45000, [] {server.start(); screen.start();}); at(55000, [] {screen.pull();});
    }, [](const Result &r) -> const char * {
        EXPECT(r.compared && !server.lost && !sim_dp().exists && gThreads == 1 && screen.refusedUs && !screen.commands && !screen.sessions && !sim_hal_monitor());
        EXPECT(!(a->page->state & ShengAudioMonitorPath) && !sim_service_memory(3) && !sim_service_memory(4) && sim_service_request(6) && sim_service_request(7)); return nullptr;}},
    {"dplook", "baldur-dp-audio=1: nothing here, either", 25, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-dp-audio", 1}}; at(44000, [] {screen.plug();}); at(45000, [] {server.start(); screen.start();});
    }, [](const Result &r) -> const char * {EXPECT(r.compared && !sim_dp().exists && gThreads == 1 && screen.refusedUs && !screen.commands && !sim_hal_monitor()); return nullptr;}},
    {"dpidle", "a monitor and nobody plays to it: the device is there, the DSP hears nothing", 30, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-dp-audio", 2}}; at(44000, [] {screen.plug();}); at(46000, [] {server.start();});
        at(47000, [] {if (!sim_hal_monitor_named("Mi Test", "BaldurMonitor-XYZ-1234")) wrong("another name");});
    }, [](const Result &r) -> const char * {EXPECT(r.compared && !server.lost && sim_hal_monitor() && !screen.commands && !sim_dp().runs && !screen.refusedUs); return nullptr;}},
    {"monitor", "a program plays to the monitor, pauses for 1 s, stops, plays again; the speakers stay off", 60, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-dp-audio", 2}}; at(44000, [] {screen.plug();});
        at(46000, [] {screen.start();}); at(66000, [] {screen.stop();}); at(67000, [] {screen.start();}); at(70000, [] {screen.stop();}); at(80000, [] {screen.start();});
    }, [](const Result &r) -> const char * {
        EXPECT(sim_dp().runs == 2 && !sim_dp().faults && screen.sessions == 3 && r.monitor > 2 * 48000 * 30 && !watch.opened && !screen.holes && !screen.lost);
        EXPECT(!sim_dp().late && !sim_dp().resyncs && !sim_dp().lost && !sim_dp().strays && !sim_dp().slipped && screen.most - screen.least < 1536); return nullptr;}},
    {"dpfirst", "the monitor was plugged in before the speakers' driver came up", 40, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-dp-audio", 2}}; at(40050, [] {screen.plug();}); at(40100, [] {screen.start(); server.start();});
    }, [](const Result &r) -> const char * {EXPECT(r.compared && r.monitor > 2 * 48000 * 20 && sim_dp().runs == 1 && !screen.lost && !server.lost); return nullptr;}},
    {"dpboth", "monitor, speakers and microphones at once, each starts and stops while the others run", 90, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-mic", 2}, {"baldur-dp-audio", 2}}; server.jitter = recorder.jitter = screen.jitter = 4;
        at(44000, [] {screen.plug();}); at(46000, [] {screen.start();}); at(50000, [] {server.start();}); at(52000, [] {recorder.start();}); at(65000, [] {screen.stop();});
        at(70000, [] {recorder.stop();}); at(72000, [] {screen.start();}); at(80000, [] {server.stop();}); at(95000, [] {server.start();}); at(100000, [] {recorder.start();});
        at(110000, [] {screen.pull();}); at(115000, [] {screen.plug();});
    }, [](const Result &r) -> const char * {
        EXPECT(r.compared > 2 * 48000 * 30 && !a->stalls && !a->page->out_late && !a->page->out_holes && !server.lost && !native_audio_sync[0] && a->starts == 2);
        EXPECT(!recorder.gaps && !recorder.jumps && !sim_hal_mic_misses() && !sim_mic().faults);
        EXPECT(r.monitor > 2 * 48000 * 40 && sim_dp().runs == 3 && !sim_dp().faults && !screen.holes && !screen.lost && !sim_dp().resyncs); return nullptr;}},
    {"dpmode", "the resolution changes three times while a film plays", 60, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-dp-audio", 2}}; at(44000, [] {screen.plug();}); at(46000, [] {screen.start();});
        at(55000, [] {screen.change();}); at(65000, [] {screen.change();}); at(65360, [] {screen.change();}); at(80000, [] {screen.stop();}); at(81000, [] {screen.change();});
    }, [](const Result &r) -> const char * {
        printf("    longest wait of the DisplayPort driver: %.1f ms\n", screen.longest / double(kMs));
        EXPECT(sim_dp().runs == 4 && !sim_dp().faults && screen.sessions == 1 && r.monitor > 2 * 48000 * 30 && screen.longest < 60 * kMs && sim_hal_monitor() && !sim_dp().up); return nullptr;}},
    {"dppull", "unplugged while a film plays: the speakers go on; plugged in again: the monitor", 60, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-dp-audio", 2}}; at(44000, [] {screen.plug();}); at(46000, [] {screen.start();});
        at(60000, [] {screen.pull();}); at(61100, [] {if (screen.playing || sim_hal_monitor()) wrong("the monitor is still listed"); server.start();});
        at(75000, [] {screen.plug();}); at(76100, [] {if (!screen.playing) wrong("the monitor is not back"); server.stop();});
    }, [](const Result &r) -> const char * {
        printf("    longest wait of the DisplayPort driver: %.1f ms\n", screen.longest / double(kMs));
        EXPECT(sim_dp().runs == 2 && !sim_dp().faults && screen.sessions == 2 && r.monitor > 2 * 48000 * 30 && r.compared && !server.lost && screen.longest < 60 * kMs); return nullptr;}},
    {"dpswap", "another monitor within the plug-in's second: the old device goes, the new one comes", 40, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-dp-audio", 2}}; at(44000, [] {screen.plug();}); at(46000, [] {screen.start();});
        at(60010, [] {screen.pull();}); at(60200, [] {screen.other();});
        at(63000, [] {if (!sim_hal_monitor_named("Other", "BaldurMonitor-ABC-0a0b")) wrong("the old name");});
    }, [](const Result &r) -> const char * {EXPECT(screen.sessions == 2 && r.monitor > 2 * 48000 * 25 && !sim_dp().faults && screen.playing && sim_dp().running); return nullptr;}},
    {"dpmany", "unplugged at 120 moments, the first 60 while the graphs are opened", 420, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-dp-audio", 2}}; screen.start();
        for (uint64_t i = 0; i < 120; ++i) {
            const uint64_t t = 44000 + i * 3000;
            at(t, [i] {screen.pullAfter = (i < 60 ? i * 8 : 480 + (i - 60) * 100) * kMs / 10 + 1; screen.plug();});
            at(t + 1800, [] {screen.pull();});
        }
    }, [](const Result &r) -> const char * {
        printf("    %u runs, %u starts of a graph, longest wait of the DisplayPort driver: %.1f ms\n", static_cast<unsigned>(sim_dp().runs), screen.starts, screen.longest / double(kMs));
        EXPECT(r.monitor && sim_dp().runs > 100 && !sim_dp().faults && screen.longest < 60 * kMs && !sim_dp().up && !screen.opened[0]); return nullptr;}},
    {"dprefuse", "the DSP refuses to start the graph: three tries, then nothing until the monitor is plugged in again", 60, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-dp-audio", 2}}; screen.refuse = WAR_OP_GRAPH_START; at(44000, [] {screen.plug();}); at(46000, [] {screen.start(); server.start();});
        at(60000, [] {if (sim_dp().faults != 3 || screen.opened[0] || screen.opened[1]) wrong("not three tries"); screen.refuse = 0; screen.pull();}); at(65000, [] {screen.plug();});
    }, [](const Result &r) -> const char * {EXPECT(r.compared && !server.lost && !a->stalls && r.monitor > 2 * 48000 * 20 && sim_dp().runs == 4 && !sim_dp().faults); return nullptr;}},
    {"dpsmall", "the DSP gives no buffer for the long packet: three tries, the speakers go on", 60, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-dp-audio", 2}}; dsp.meagre = true; at(44000, [] {screen.plug();}); at(46000, [] {screen.start(); server.start();});
        at(46500, [] {screen.pull();}); at(49000, [] {screen.plug();});
    }, [](const Result &r) -> const char * {
        EXPECT(r.compared && !server.lost && !a->stalls && !a->page->out_late && sim_dp().faults == 3 && !sim_dp().up && !screen.opened[0] && !screen.opened[1] && screen.longest < 600 * kMs); return nullptr;}},
    {"dpdeaf", "the DSP answers nothing for the monitor any more, then it is unplugged: the DisplayPort driver waits a second at most", 60, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-dp-audio", 2}}; at(44000, [] {screen.plug();}); at(46000, [] {screen.start(); server.start();});
        at(55000, [] {screen.troubled = true; screen.deaf = true;}); at(55500, [] {screen.pull();}); at(60000, [] {screen.deaf = false;}); at(62000, [] {screen.plug();});
        at(64000, [] {screen.troubled = false;});
    }, [](const Result &r) -> const char * {
        printf("    longest wait of the DisplayPort driver: %.1f ms\n", screen.longest / double(kMs));
        EXPECT(r.compared && !server.lost && !a->stalls && sim_dp().runs == 2 && sim_dp().running && r.monitor > 2 * 48000 * 25 && screen.longest < 1000 * kMs && !screen.late); return nullptr;}},
    {"dpstuck", "the controller takes no samples: three tries; the speakers go on", 60, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-dp-audio", 2}}; screen.stuck = true; at(44000, [] {screen.plug();}); at(46000, [] {screen.start(); server.start();});
    }, [](const Result &r) -> const char * {EXPECT(r.compared && !server.lost && !a->stalls && sim_dp().faults == 3 && !sim_dp().up && !screen.opened[0] && !r.monitor); return nullptr;}},
    {"dpstall", "it stands still for half a second: back in step", 60, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-dp-audio", 2}}; at(44000, [] {screen.plug();}); at(46000, [] {screen.start();});
        at(60000, [] {screen.stuck = true;}); at(60500, [] {screen.stuck = false;});
    }, [](const Result &r) -> const char * {EXPECT(r.monitor > 2 * 48000 * 40 && sim_dp().runs == 1 && !sim_dp().faults && sim_dp().resyncs >= 1 && sim_dp().resyncs <= 2 && sim_dp().running); return nullptr;}},
    {"dplost", "answers get lost", 60, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-dp-audio", 2}}; at(44000, [] {screen.plug();}); at(46000, [] {screen.start();});
        for (uint64_t t = 50000; t < 80000; t += 1700) at(t, [] {screen.loseDone = 1 + chance() % 3;});
    }, [](const Result &r) -> const char * {EXPECT(r.monitor > 2 * 48000 * 40 && sim_dp().runs == 1 && !sim_dp().faults && sim_dp().lost > 10 && !screen.holes); return nullptr;}},
    {"dpcrash", "the DSP crashes while a film plays: the device goes, the DisplayPort driver never waits for it", 40, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-dp-audio", 2}}; at(44000, [] {screen.plug();}); at(46000, [] {screen.start(); server.start();});
        at(55000, [] {screen.troubled = true; dsp.crash();}); at(55100, [] {watch.faulted = true;}); at(57000, [] {if (sim_hal_monitor()) wrong("the monitor is still listed"); screen.pull();}); at(60000, [] {screen.plug();});
    }, [](const Result &r) -> const char * {EXPECT(r.done && sim_dp().dead && !sim_dp().up && !sim_hal_monitor() && screen.longest < 5 * kMs && sim_chip_reset(0)); return nullptr;}},
    {"dpdrift", "the monitor's clock is 0.02 % off for five minutes, each way: no step, no gap", 620, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-dp-audio", 2}}; screen.slower = 1.0002; at(44000, [] {screen.plug();}); at(46000, [] {screen.start();});
        at(345000, [] {screen.slower = 0.9998;});
    }, [](const Result &r) -> const char * {
        printf("    a frame plays %.1f to %.1f ms after its time\n", screen.least / 48, screen.most / 48);
        EXPECT(r.monitor > 2 * 48000 * 500ull && sim_dp().runs == 1 && !sim_dp().resyncs && !sim_dp().late && !screen.holes && !screen.lost && screen.most - screen.least < 2048); return nullptr;}},
    {"dpwild", "it is 0.3 % off: still followed", 330, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-dp-audio", 2}}; screen.slower = 1.003; at(44000, [] {screen.plug();}); at(46000, [] {screen.start();});
    }, [](const Result &r) -> const char * {
        printf("    a frame plays %.1f to %.1f ms after its time\n", screen.least / 48, screen.most / 48);
        EXPECT(r.monitor && sim_dp().runs == 1 && !sim_dp().resyncs && !screen.holes && screen.most - screen.least < 4096); return nullptr;}},
    {"dplevel", "volume and mute of the monitor; the speakers' stay as they are", 50, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-dp-audio", 2}}; screen.levelled = true; at(44000, [] {screen.plug();}); at(46000, [] {screen.start(); server.start();});
        at(52000, [] {sim_hal_monitor_level(0.5f, 0);}); at(58000, [] {sim_hal_monitor_level(0.5f, 1);}); at(64000, [] {sim_hal_monitor_level(0, 0);}); at(70000, [] {sim_hal_monitor_level(1, 0);});
    }, [](const Result &r) -> const char * {
        const int full = screen.peak(48000, 52000, 0), half = screen.peak(54000, 58000, 0), mute = screen.peak(60000, 64000, 0), zero = screen.peak(66000, 70000, 1), again = screen.peak(72000, 80000, 1);
        printf("    peaks: full %d, at a half %d, muted %d, at nothing %d, full again %d\n", full, half, mute, zero, again);
        EXPECT(full > 16300 && full < 16400 && half > 3600 && half < 3700 && !mute && !zero && again > 16300 && r.compared && !server.lost); return nullptr;}},
    {"dplate", "the audio server misses half a second now and then", 60, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-dp-audio", 2}}; at(44000, [] {screen.plug();}); at(46000, [] {screen.start();});
        for (uint64_t t = 60000; t < 80000; t += 5000) {at(t, [] {screen.absent = true;}); at(t + 500, [] {screen.absent = false;});}
    }, [](const Result &r) -> const char * {EXPECT(r.monitor && sim_dp().runs == 1 && !sim_dp().faults && screen.lost > 0); return nullptr;}},
    {"dprestart", "macOS restarts while both play: closed in time", 30, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-dp-audio", 2}}; at(44000, [] {screen.plug();}); at(46000, [] {server.start(); screen.start();}); at(60000, [] {other.start([] {
            (void)gPower(nullptr, nullptr, kIOMessageSystemWillRestart, nullptr, nullptr, 0);
            if (gTicks > 60600 * kMs) wrong("shutdown takes too long");
            if (screen.running[0] || screen.running[1]) wrong("the monitor's stream runs into the restart");
            watch.faulted = true;
        });}); at(62000, [] {screen.pull();});
    }, [](const Result &) -> const char * {EXPECT(sim_chip_reset(0) && !sim_dp().up && screen.longest < 5 * kMs); return nullptr;}},
    {"dpsleep", "sleep while a film plays: closed before, back afterwards", 50, [] {
        gArguments = {{"baldur-audio", 2}, {"baldur-dp-audio", 2}}; at(44000, [] {screen.plug();}); at(46000, [] {screen.start();});
        at(60000, [] {other.start([] {
            (void)gPower(nullptr, nullptr, kIOMessageSystemWillSleep, nullptr, nullptr, 0);
            if (sim_dp().up || screen.opened[0]) wrong("the monitor's stream is open while macOS sleeps");
            IOSleep(5000);
            if (sim_dp().up) wrong("it opened again");
            (void)gPower(nullptr, nullptr, kIOMessageSystemHasPoweredOn, nullptr, nullptr, 0);
        });});
    }, [](const Result &r) -> const char * {EXPECT(sim_dp().runs == 2 && sim_dp().running && r.monitor > 2 * 48000 * 25 && !sim_dp().faults); return nullptr;}},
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
    // Every second run with the microphones; half of those with trouble on their side, too.
    const bool mic = seed & 1, micTrouble = seed & 2;
    if (mic) {
        gArguments.push_back({"baldur-mic", 2});
        recorder.jitter = 1 + chance() % 12;
        recorder.troubled = true;
        dsp.keepsReads = chance() & 1;
        dsp.micSlower = 1 + (static_cast<double>(chance() % 401) - 200) * 1e-6;
        sim_codec.second = chance() & 1;
        const unsigned more = 2 + chance() % 14;
        for (unsigned i = 0; i < more; ++i) {
            const uint64_t t = 41000 + chance() % 45000, length = 1 + chance() % 1500;
            switch (chance() % (micTrouble ? 14 : 7)) {
            case 0: case 1: case 2: case 3: at(t, [] {recorder.start();}); break;
            case 4: case 5: case 6: at(t, [] {recorder.stop();}); break;
            case 7: case 8: at(t, [] {dsp.loseRead += 1 + chance() % 9;}); break;
            case 9: at(t, [] {dsp.micStuck = true;}); at(t + length, [] {dsp.micStuck = false;}); break;
            case 10: at(t, [] {sim_codec.busError = 1;}); break;
            case 11: at(t, [] {sim_codec.absent = 1;}); at(t + length, [] {sim_codec.absent = 0;}); break;
            case 12: case 13: {
                static const uint32_t ops[] = {WAR_OP_GRAPH_OPEN, WAR_OP_SET_CFG, WAR_OP_GRAPH_PREPARE, WAR_OP_GRAPH_START, WAR_OP_GRAPH_STOP, WAR_OP_GRAPH_CLOSE, WAR_OP_PRM_REQUEST, WAR_OP_MEM_MAP};
                const uint32_t op = ops[chance() % 8];
                at(t, [op] {dsp.micRefuse = op;}); at(t + length, [] {dsp.micRefuse = 0;});
                break;
            }
            }
        }
        at(87900, [] {recorder.stop(); dsp.loseRead = 0; sim_codec.busError = 0;});
        at(89100, [] {recorder.start();});
    }
    at(88000, [] {server.stop();});
    at(89000, [] {harmed = a->broken || a->stalls >= 3 || a->loaded != 3; server.start();});
    const Result r = simulate(52);
    const struct sim_mic end = sim_mic();
    if (gVerbose && mic) printf("    microphones: %d runs, %d faults, %u recordings, %u blocks, %u gaps\n", end.runs, end.faults, recorder.recordings, recorder.blocks, recorder.gaps);
    if (mic && !gBroken && end.ready && end.faults < 3 && recorder.running && !recorder.locked) {
        printf("    seed %u: nothing recorded at the end (why %s, %d faults, %d runs)\n", seed, end.why ? end.why : "-", end.faults, end.runs); return 1;}
    if (mic && !gBroken && !micTrouble && !dsp.lossy && end.faults) {printf("    seed %u: %d microphone faults without a reason (%s)\n", seed, end.faults, end.why ? end.why : "-"); return 1;}
    if (gBroken) {printf("    seed %u: %ld rules broken (stalls %u, broken %d)\n", seed, gBroken, a->stalls, a->broken); return 1;}
    if (!harmed && !a->broken && a->stalls < 3 && !sim_chip_audible(0) && gTicks > 0 && a->serving) {printf("    seed %u: silent at the end (why %s)\n", seed, a->why ? a->why : "-"); return 1;}
    return r.compared ? 0 : 2;
}

// The same with a monitor: plugged in, pulled out and switched to other resolutions at random, with trouble on the DSP's side in half of the
// runs. The rules hold; the speakers lose nothing; and in the end, plugged in afresh, the monitor plays.
static int fuzzMonitor(uint32_t seed)
{
    gSeed = seed * 2246822519u + 54321;
    gArguments = {{"baldur-audio", 2}, {"baldur-dp-audio", 2}};
    const bool trouble = seed & 1;
    server.jitter = 1 + chance() % 12;
    screen.jitter = 1 + chance() % 12;
    screen.keepsDone = chance() & 1;
    screen.slower = 1 + (static_cast<double>(chance() % 801) - 400) * 1e-6;
    if (seed & 2) {
        gArguments.push_back({"baldur-mic", 2});
        recorder.jitter = 1 + chance() % 12;
        at(46000 + chance() % 20000, [] {recorder.start();});
    }
    const unsigned events = 4 + chance() % 24;
    for (unsigned i = 0; i < events; ++i) {
        const uint64_t t = 41000 + chance() % 45000, length = 1 + chance() % 2500;
        switch (chance() % (trouble ? 18 : 13)) {
        case 0: case 1: case 2: at(t, [] {screen.plug();}); break;
        case 3: at(t, [] {screen.other();}); break;
        case 4: case 5: at(t, [] {screen.pull();}); break;
        case 6: at(t, [] {screen.change();}); break;
        case 7: case 8: at(t, [] {screen.start();}); break;
        case 9: at(t, [] {screen.stop();}); break;
        case 10: case 11: at(t, [] {server.start();}); break;
        case 12: at(t, [] {server.stop();}); break;
        case 13: at(t, [] {screen.stuck = true;}); at(t + length, [] {screen.stuck = false;}); break;
        case 14: at(t, [] {screen.deaf = true;}); at(t + length, [] {screen.deaf = false;}); break;
        case 15: at(t, [] {screen.loseDone += 1 + chance() % 9;}); break;
        case 16: case 17: {
            static const uint32_t ops[] = {WAR_OP_GRAPH_OPEN, WAR_OP_SET_CFG, WAR_OP_GRAPH_PREPARE, WAR_OP_GRAPH_START, WAR_OP_GRAPH_STOP, WAR_OP_GRAPH_CLOSE};
            const uint32_t op = ops[chance() % 6];
            at(t, [op] {screen.refuse = op;}); at(t + length, [] {screen.refuse = 0;});
            break;
        }
        }
    }
    screen.troubled = trouble;
    at(89000, [] {screen.stuck = screen.deaf = false; screen.refuse = screen.loseDone = 0; screen.pull();});
    at(92000, [] {screen.plug(); screen.start(); server.start();});
    const Result r = simulate(60);
    const struct sim_dp s = sim_dp();
    if (gVerbose) printf("    monitor: %d runs, %d faults, %u sessions, %llu samples compared, longest wait %.1f ms\n", s.runs, s.faults, screen.sessions, r.monitor, screen.longest / double(kMs));
    const char *what = gBroken ? "rules broken" : !a->serving ? nullptr : !s.running || s.back < 100 || !screen.playing ? "the monitor is silent at the end" : !r.monitor ? "nothing compared" :
                       a->broken || a->stalls || server.lost || a->page->out_late || !sim_chip_audible(0) ? "the speakers suffer" :
                       (seed & 2) && (recorder.gaps || !recorder.locked) ? "the microphones suffer" :
                       !trouble && (s.runs == 0 || s.faults || s.lost || s.bad) ? "a fault without a reason" : nullptr;
    if (what) {printf("    monitor seed %u: %s (%ld, why %s)\n", seed, what, gBroken, s.why ? s.why : "-"); return 1;}
    return 0;
}

int main(int argc, char **argv)
{
    FILE *f = argc > 1 ? fopen(argv[1], "rb") : nullptr;
    if (!f) {printf("usage: stream_host aw882xx_acf.bin [scenario | seed]\n"); return 2;}
    gAcfLength = static_cast<uint32_t>(fread(gAcf, 1, sizeof gAcf, f));
    fclose(f);
    int failed = 0;
    if (argc > 3) {gVerbose = true; return fuzzMonitor(static_cast<uint32_t>(atoi(argv[3])));}          // stream_host FILE monitor SEED
    if (argc > 2 && atoi(argv[2])) {gVerbose = true; return fuzz(static_cast<uint32_t>(atoi(argv[2])));}
    for (const Scenario &s : scenarios) {
        if (argc > 2 && strcmp(argv[2], s.name)) continue;
        printf("%-8s %s\n", s.name, s.what);
        failed += finish(begin([&] {
            gVerbose = argc > 2;
            s.prepare();
            const Result r = simulate(s.seconds);
            const char *missing = s.expect(r);
            if (!missing && server.erased && strcmp(s.name, "again") && strcmp(s.name, "races") && strcmp(s.name, "dozes") && strcmp(s.name, "rests")) missing = "samples were thrown away at the end of a run";
            if (missing) printf("    FAILED: %s\n", missing);
            if (recorder.recordings)
                printf("    recorded: %u blocks compared, %u gaps, %u jumps; what is heard is %.1f to %.1f ms behind its time, off by %.4f of 0.25; first sound after %.0f ms\n",
                       recorder.blocks, recorder.gaps, recorder.jumps, recorder.least / 48, recorder.most / 48, recorder.worst,
                       recorder.soundAt ? static_cast<double>(recorder.soundAt - recorder.startedAt) / kMs : 0.0);
            if (screen.sessions)
                printf("    monitor: %llu samples compared, %d runs, a frame plays %.1f to %.1f ms after its time\n", r.monitor, sim_dp().runs, r.monitor ? screen.least / 48 : 0, r.monitor ? screen.most / 48 : 0);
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
    int wrongs = 0;
    for (uint32_t seed = 1; seed <= runs;) {
        pid_t p[8];
        unsigned n = 0;
        for (; n < 8 && seed <= runs; ++n, ++seed) p[n] = begin([seed] {return fuzzMonitor(seed);}, 300);
        while (n) wrongs += finish(p[--n]) != 0;
    }
    printf("random   %u runs with a monitor: wrong %d\n", runs, wrongs);
    bad += wrongs;
    printf(failed || bad ? "FAILED\n" : "ok\n");
    return failed || bad;
}

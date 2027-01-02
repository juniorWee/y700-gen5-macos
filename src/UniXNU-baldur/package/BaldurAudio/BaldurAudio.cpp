// SPDX-License-Identifier: BSD-2-Clause-Patent
// Sound from the built-in speakers of the Lenovo Legion Y700 Gen 5 (TB323FU "baldur", SM8850P).
//
//   macOS audio server -> ShengAudio.driver (plug-in, hal/) -> ring in shared memory -> this thread -> audio DSP -> I2S -> two AW88461
//
// This thread starts the audio DSP (BaldurAudioPas.cpp), talks to it over shared memory (GLINK channel "adsp_apps", AudioReach packets),
// builds one playback graph to the primary I2S, keeps it fed with 10 ms periods and looks after the amplifiers (BaldurAudioAmp.c).
//
// From UniXNU-wuji's WujiAudio.cpp (sister tablet, same SoC, DSP and I2S; device-verified), itself from UniXNU-sheng's AudioProbe.cpp: the
// link, the graphs, the power-up ladder, the stream. From iceland's IcelandAudioProbe.cpp (macOS on this SoC): the lead, the high-pass.
//
// Order that protects the speakers: the I2S clock runs and zeros demonstrably come back -> amplifiers on, muted -> status good -> zeros
// again -> mutes off, attenuation ramped to a level 20 dB under Android's -> sound. Going down: zeros, muted, off, then the graph stops.
// While an amplifier is on its status is read every 50 ms. A tripped protection means reset and silence until the next boot. Both
// amplifiers play or none does.
//
// Boot arguments (nothing at all happens without the first):
//   baldur-audio       1 look (read identification, start nothing), 2 sound, 3 like 2 with the amplifiers left off
//   baldur-audio-db    decibels below Android's level, default 20, at least 12
//   baldur-audio-effect 0: the sound as it is, 1: corrected for these speakers, 2 (default): music, 3: film (hal/SpeakerEffect.h); also in the menu
//   baldur-audio-tone  1: after the start half a second of 1 kHz left, then right, at -12 dBFS (on top of the 20 dB)
//   baldur-audio-fw    firmware partition: 0 the active slot's, 1 modem_a, 2 modem_b
//   baldur-mic         the microphones: BaldurAudioMic.cpp
//   baldur-dp-audio    2: sound for a monitor on the USB-C connector: BaldurAudioDp.cpp
//   baldur-audio-rest  1: while macOS sleeps the DSP holds no graph and no clock for us; it would keep the chip's main supply on (default 0)
//   baldur-adsp        stop early: 1 after the votes, 2 after the DSP's device tree, 3 DSP running, 4 DSP's audio framework ready
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOService.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <libkern/c++/OSMetaClass.h>
#include <mach/kmod.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include "BaldurAudio.h"
#include "BaldurAudioBoard.h"
#include "BaldurAudioDp.h"
#include "BaldurAudioFilter.h"
#include "BaldurAudioMic.h"

extern "C" uint32_t baldur_panel_turn(void);                        // PanelTurn.cpp: 90 or 270
#include "BaldurAudioReach.h"
#include "BaldurPlatform/BaldurSwitch.h"
#include "BaldurSensors/BaldurSensors.h"
#include "ShengAudioAbi.h"
extern "C" {
#include "QcomGlink.h"
#include "QcomSmem.h"
#include "QcomSmp2p.h"
extern kmod_info_t g_kernel_kmod_info;
// ShengAudioService.cpp; its class constructors are taken out of the kernel's constructor list by the build and run below.
void native_audio_service_static_init(void) __asm__("__GLOBAL__sub_I_ShengAudioService.cpp");
void sheng_audio_service_start(void);
extern volatile int32_t native_audio_service[8];
// The tablet's aw882xx_acf.bin, put in by the build from local/audio-fw.
extern const uint8_t baldur_audio_acf[];
extern const uint32_t baldur_audio_acf_len;

// What BootLog.c prints (weak there; upstream's names and meanings).
// [adsp]: 0 step (negative: failed there), 1 error, 3 the DSP's state bits (-1 none), 4 shared memory items found, 7 1 started by us,
// 8 ms from start to ready, 9/10 GLINK messages in/out, 11 channel up | version agreed << 14 | broken << 15, 12 channels nobody here knows,
// 13 last secure-world result, 14 ms to the GLINK agreement, 15 framework queries.
volatile int32_t native_adsp_stats[16];
char native_adsp_text[96];
// 0 packets sent, 1 tried again, 2 failed, 7 length of the failed one
volatile int32_t native_adsp_audio[8];
// [audio]: 0 step (negative: failed there), 1 last DSP status, 2 answers, 3 memory handle, 4/5 periods sent/returned, 6 amplifiers that
// answer, 7 amplifiers whose clock locked, 8 graph steps refused, 9 SMMU result, 10 bus result, 11 clock votes, 12 last opcode, 13 bus
// failures, 14 tones, 15 ms until the framework was ready
volatile int32_t native_audio_stats[16];
volatile uint32_t native_audio_amps[6][4];      // per amplifier: address << 16 | id, reset pin, status, registers << 16 | attenuation
volatile int32_t native_audio_sync[5];          // 0 resynchronised, 1/2 least/most drift, 4 steady distance (frames)
volatile uint64_t native_audio_requests[17];    // the last 16 requests: ms << 4 | selector; [16] how many
volatile int32_t native_audio_passed;
volatile uint64_t native_audio_pa;
}

namespace {

constexpr uint32_t kRate = SHENG_AUDIO_RATE, kPeriod = SHENG_AUDIO_PERIOD_FRAMES, kRingFrames = SHENG_AUDIO_RING_FRAMES;
constexpr uint32_t kPeriodBytes = kPeriod * 4;                      // 16-bit stereo
constexpr uint32_t kSlots = 16, kInFlight = 6, kLadder = 8;         // periods: buffers, queued while playing, queued while powering up
constexpr uint32_t kLead = 30 * kPeriod, kLeadMost = 24000;         // frames the audio server has to be ahead
constexpr uint32_t kPort = 0x2001, kIntentBytes = 512, kIntents = 20, kAnswers = 16;
constexpr uint32_t kCheckMs = 50, kStallMs = 200, kWriteMs = 30, kKeepMs = 5000, kRetryMs = 1000, kMaxStalls = 3;
constexpr uint32_t kFatal = 1, kReady = 2;                          // bits of the DSP's "slave-kernel" entry
// out_consumed while nobody takes samples (all of them are late then): the ring is clean and a request may open it, or not yet clean.
constexpr uint64_t kNobody = ~0ull, kCleaning = kNobody - 1;
constexpr uint32_t kTonePeriods = 100;
static_assert(kSlots * kPeriodBytes <= BA_DP_DMA_OFFSET);           // behind them the monitor's pieces
static_assert(!(kRingFrames & (kRingFrames - 1)));

enum {StMapped = 1, StSurveyed, StSmp2p, StStarted, StReady, StGlink, StChannel, StFramework};                      // [adsp] 0
enum {AuLooked = 1, AuAmplifiers, AuProfile, AuSmmu, AuPins, AuClocks, AuGraphs, AuMapped, AuServing, AuPlayed};    // [audio] 0

struct Audio {
    uint32_t level, stop, slot, quieter, tone;                      // boot arguments

    // The link to the DSP.
    volatile uint32_t *smem, *mutex, *ipcc;
    QcomSmem memory;
    QcomSmemPartition partition;
    QcomSmp2p state;
    QcomGlink glink;
    QcomGlinkChannel *channel;
    uint8_t *intents;
    uint64_t glinkAt;
    uint32_t slave, token, handle, answerHead, answerCount;
    bool agreed;
    WarAnswer answer[kAnswers];

    // The path to the speakers.
    volatile uint32_t *smmu, *samples;
    uint64_t samplesForDsp;
    unsigned loaded;                                                // amplifiers that hold their verified profile

    // The service.
    IOBufferMemoryDescriptor *control, *ring;
    ShengAudioControl *page;
    uint32_t *frame;                                                // the ring, left | right << 16
    uint64_t anchor, hz;                                            // kept here: the page is writable for the plug-in
    volatile uint32_t want, generation, published, serving, quiet;  // quiet: kGoesDown, kSleeps
    volatile uint32_t open;                                         // the path: the DSP has the graphs and holds the clocks for us
    uint64_t raiseAt;                                               // it did not come back after a sleep: when to try again, and how long to wait
    uint32_t patience, granted;                                     // granted: 1 the macros' block, 2 the codec's, 4 the bit clock

    // The stream; periods are numbered on the time line that starts at anchor.
    BaldurSpeaker filter[2];
    uint64_t next, done, first, settled, mark, returnedAt, checkedAt, startedAt, stopAt, retryAt;
    int64_t distance;
    volatile uint32_t powered;                                      // amplifiers that are on
    uint32_t written, inFlight, stalls, starts, failed, toneLeft, sent, checks, strays, silent;
    uint32_t before[4];                                             // the page's counters when the run began, for its log line
    bool running, warm, dry, broken, noted, measured;
    const char *why;
} *a;

IOLock *gWaitLock;
bool gWoken;
uint32_t gGiveBack = 0;                                             // baldur-audio-rest, debug.baldur_audio_rest: 1 gives graphs and clocks back while macOS sleeps
enum : uint32_t {kGoesDown = 1, kSleeps = 2};
volatile uint32_t gEffect = 2;                                      // which sound (hal/SpeakerEffect.h): 0 as it is, 1 corrected, 2 music, 3 film

uint64_t now()                                                      // milliseconds
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000;
}
inline void barrier() {__asm__ volatile("dsb sy" ::: "memory");}

void wake()
{
    IOLockLock(gWaitLock);
    gWoken = true;
    IOLockWakeup(gWaitLock, &gWoken, true);
    IOLockUnlock(gWaitLock);
}
void nap(uint32_t ms)                                               // or until a request comes; shorter while the sensors talk to the DSP
{
    ms = baldur_monitor_pace(baldur_mic_pace(baldur_sensors_pace(ms)));
    AbsoluteTime until;
    clock_interval_to_deadline(ms, kMillisecondScale, &until);
    IOLockLock(gWaitLock);
    if (!gWoken) (void)IOLockSleepDeadline(gWaitLock, &gWoken, until, THREAD_UNINT);
    gWoken = false;
    IOLockUnlock(gWaitLock);
}

bool adspFailed(int step, int error)
{
    native_adsp_stats[0] = -step;
    native_adsp_stats[1] = error;
    BA_LOG("DSP step %d failed: %d", step, error);
    return false;
}
bool audioFailed(int step, int error)
{
    native_audio_stats[0] = -step;
    native_audio_stats[1] = error;
    BA_LOG("step %d failed: %d", step, error);
    return false;
}
void note(const char *prefix, const char *text) {snprintf(native_adsp_text, sizeof native_adsp_text, "%s%s", prefix, text);}

// ---- shared memory and doorbells ----------------------------------------------------------------------------------------------------

void ring(uint32_t signal)
{
    barrier();
    a->ipcc[0x0c / 4] = BA_IPCC_LPASS << 16 | signal;               // SEND
    barrier();
}
void ringGlink(void *) {ring(BA_SIGNAL_GLINK);}

volatile uint8_t *item(uint16_t id, uint32_t *size)
{
    uint32_t at = 0, bytes = 0;
    if (qcom_smem_find(&a->memory, &a->partition, id, &at, &bytes)) return nullptr;
    if (size) *size = bytes;
    return a->memory.base + at;
}

// The lock all processors allocate under, 10 ms at most. Every driver on this side is owner 1: two of them allocating in the same
// microseconds would both believe they hold it. The battery driver does so in its first second, and BaldurDrivers.cpp starts the drivers
// seconds apart.
int allocate(uint16_t id, uint32_t size)
{
    uint32_t owner = 0;
    for (unsigned i = 0; i < 1000 && owner != 1; ++i) {
        a->mutex[0] = 1;
        barrier();
        owner = a->mutex[0];
        if (owner != 1) IODelay(10);
    }
    if (owner != 1) {
        BA_LOG("shared memory lock held by processor %u", owner);
        return -16;
    }
    const int rc = qcom_smem_alloc(&a->memory, &a->partition, id, size);
    barrier();
    a->mutex[0] = 0;
    barrier();
    return rc == QcomSmemExists ? 0 : rc;
}

void crashReason()
{
    QcomSmemPartition global;
    uint32_t at = 0, size = 0, n = 0;
    char text[80];
    if (qcom_smem_partition(&a->memory, QCOM_SMEM_HOST_GLOBAL, QCOM_SMEM_HOST_GLOBAL, &global) ||
        qcom_smem_find(&a->memory, &global, BA_ITEM_CRASH, &at, &size)) return;
    for (; n < size && n < sizeof text - 1 && a->memory.base[at + n]; ++n) {
        const char c = static_cast<char>(a->memory.base[at + n]);
        text[n] = c >= 32 && c < 127 ? c : '.';
    }
    text[n] = 0;
    if (!n) return;
    note("crash: ", text);
    BA_LOG("the DSP says: \"%s\"", text);
}

// Reads only.
bool survey()
{
    a->smem = baldur_audio_map(BA_SMEM_PA, BA_SMEM_BYTES);
    if (!a->smem) return adspFailed(StMapped, -12);
    a->memory = {reinterpret_cast<volatile uint8_t *>(a->smem), static_cast<uint32_t>(BA_SMEM_BYTES)};
    native_adsp_stats[0] = StMapped;
    const int rc = qcom_smem_partition(&a->memory, QCOM_SMEM_HOST_APPS, BA_ADSP_PID, &a->partition);
    if (rc) return adspFailed(StSurveyed, rc);
    int32_t found = 1 << 8;
    static const uint16_t kItems[5] = {BA_SMP2P_IN, BA_SMP2P_OUT, BA_ITEM_GLINK, BA_ITEM_GLINK_TX, BA_ITEM_GLINK_RX};
    for (unsigned i = 0; i < 5; ++i) if (item(kItems[i], nullptr)) found |= 1 << i;
    native_adsp_stats[3] = -1;
    if (volatile uint8_t *in = item(BA_SMP2P_IN, nullptr)) {
        QcomSmp2p view = {};
        view.in = reinterpret_cast<volatile uint32_t *>(in);
        view.remote_pid = BA_ADSP_PID;
        const int entry = qcom_smp2p_check_in(view.in, 0, BA_ADSP_PID) ? -1 : qcom_smp2p_find_in(&view, "slave-kernel");
        if (entry >= 0) native_adsp_stats[3] = static_cast<int32_t>(a->slave = qcom_smp2p_in_value(&view, entry));
    }
    native_adsp_stats[4] = found;
    native_adsp_stats[0] = StSurveyed;
    BA_LOG("shared memory: DSP partition %#x+%#x, items %#x (1 their state, 2 ours, 4-10 link), DSP state %d (-1 never started)",
           a->partition.offset, a->partition.size, found & 0xff, native_adsp_stats[3]);
    return true;
}

// ---- the link -----------------------------------------------------------------------------------------------------------------------

void serviceState()
{
    if (!a->state.out) return;
    if (!a->state.in) {
        volatile uint32_t *in = reinterpret_cast<volatile uint32_t *>(item(BA_SMP2P_IN, nullptr));
        if (!in || qcom_smp2p_check_in(in, 0, BA_ADSP_PID)) return;
        a->state.in = in;
    }
    uint32_t value = 0, changed = 0;
    if (qcom_smp2p_service(&a->state, "slave-kernel", &value, &changed)) ring(BA_SIGNAL_SMP2P);
    a->slave = value;
    native_adsp_stats[3] = static_cast<int32_t>(value);
    if (changed) BA_LOG("DSP state %#x (1 crashed, 2 ready, 4 takes over its votes)", value);
    if (changed & value & kFatal) crashReason();
}

void serviceGlink()
{
    QcomGlink *g = &a->glink;
    if (!a->channel) return;
    if (!g->rx.data) {
        uint32_t size = 0;
        if (volatile uint8_t *rx = item(BA_ITEM_GLINK_RX, &size)) qcom_glink_set_rx(g, rx, size);
    }
    (void)qcom_glink_poll(g);
    baldur_sensors_service(a->slave);                               // the accelerometer shares this link
    baldur_mic_link(g, a->channel, a->slave);                       // and the microphones, even this channel
    baldur_monitor_link(g, a->channel, a->slave);                   // and the monitor's sound
    QcomGlinkChannel *c = a->channel;
    if (g->version_agreed && !a->agreed) {
        a->agreed = true;
        native_adsp_stats[14] = static_cast<int32_t>(now() - a->glinkAt);
        BA_LOG("link agreed after %d ms", native_adsp_stats[14]);
    }
    if (g->version_agreed && !c->initiator && !c->remote_open && !c->up && now() - a->glinkAt > 5000) {
        BA_LOG("the DSP did not open %s: opening it from here", c->name);
        c->initiator = 1;
        c->open_sent = 0;
    }
    native_adsp_stats[9] = static_cast<int32_t>(g->rx_messages);
    native_adsp_stats[10] = static_cast<int32_t>(g->tx_messages);
    native_adsp_stats[11] = c->up | g->version_agreed << 14 | g->broken << 15;
    if (native_adsp_stats[12] != static_cast<int32_t>(g->unknown_opens)) {
        native_adsp_stats[12] = static_cast<int32_t>(g->unknown_opens);
        if (!(a->slave & kFatal)) note("opens: ", g->unknown_names);
    }
}

void service() {serviceState(); serviceGlink();}

template <typename F> bool waitUntil(uint32_t ms, uint32_t step, F done)
{
    const uint64_t end = now() + ms;
    for (;;) {
        service();
        if (done()) return true;
        if (now() >= end) return false;
        nap(step);
    }
}

void receive(void *, QcomGlinkChannel *, const uint8_t *data, uint32_t length)
{
    WarAnswer r;
    if (baldur_audio_ar_parse(data, length, &r) == WarBad) return;
    native_audio_stats[2] = native_audio_stats[2] + 1;
    native_audio_stats[12] = static_cast<int32_t>(r.opcode);
    if (baldur_monitor_answer(&r) || baldur_mic_answer(&r)) return;
    if (a->answerCount == kAnswers) {++a->strays; return;}
    a->answer[(a->answerHead + a->answerCount++) % kAnswers] = r;
}
void channelState(void *, QcomGlinkChannel *c, int up) {BA_LOG("channel %s %s", c->name, up ? "open" : "closed");}

bool pop(WarAnswer &r)
{
    if (!a->answerCount) return false;
    r = a->answer[a->answerHead];
    a->answerHead = (a->answerHead + 1) % kAnswers;
    --a->answerCount;
    return true;
}
bool nextAnswer(WarAnswer &r, uint32_t ms, uint32_t step) {return pop(r) || waitUntil(ms, step, [&r] {return pop(r);});}
void drain()
{
    WarAnswer r;
    service();
    while (pop(r)) {}
}

bool send(const uint8_t *packet, uint32_t length, uint32_t ms)
{
    int rc = QcomGlinkAgain;
    if (length && a->channel)
        (void)waitUntil(ms, 1, [&] {
            if (a->slave & kFatal) return true;
            if (!a->channel->up) return false;
            rc = qcom_glink_send(&a->glink, a->channel, packet, length);
            if (rc == QcomGlinkAgain) native_adsp_audio[1] = native_adsp_audio[1] + 1;
            return rc != QcomGlinkAgain;
        });
    if (rc != QcomGlinkOk) {
        native_adsp_audio[2] = native_adsp_audio[2] + 1;
        native_adsp_audio[7] = static_cast<int32_t>(length);
        return false;
    }
    native_adsp_audio[0] = native_adsp_audio[0] + 1;
    serviceGlink();                                                 // out with it now
    return true;
}

void returned(const WarAnswer &r);

// One command and its answer, 2 s at most.
bool command(const uint8_t *packet, uint32_t length, uint32_t opcode)
{
    native_audio_stats[1] = -60;
    if (send(packet, length, 2000)) {
        const uint64_t end = now() + 2000;
        for (WarAnswer r; now() < end && !(a->slave & kFatal);) {
            if (!nextAnswer(r, 100, 1)) continue;
            if (r.opcode == WAR_OP_WRITE_DONE) {
                returned(r);
                native_audio_passed = native_audio_passed + 1;
                continue;
            }
            const bool mapped = r.opcode == WAR_OP_MEM_MAP_DONE && opcode == WAR_OP_MEM_MAP;
            const bool clocks = (r.opcode == WAR_OP_PRM_REQUEST_DONE && opcode == WAR_OP_PRM_REQUEST) ||
                                (r.opcode == WAR_OP_PRM_RELEASE_DONE && opcode == WAR_OP_PRM_RELEASE);
            if (!mapped && !clocks && !(r.opcode == WGPR_OP_BASIC_RESULT && r.result_opcode == opcode)) continue;
            if (mapped) native_audio_stats[3] = static_cast<int32_t>(a->handle = r.handle);
            native_audio_stats[1] = mapped ? 0 : static_cast<int32_t>(r.status);
            if (native_audio_stats[1]) BA_LOG("the DSP refuses %#x: %#x", opcode, native_audio_stats[1]);
            return !native_audio_stats[1];
        }
    }
    BA_LOG("the DSP does not answer %#x", opcode);
    return false;
}

// ---- the DSP ------------------------------------------------------------------------------------------------------------------------

bool startDsp()
{
    a->mutex = baldur_audio_map(BA_SMEM_MUTEX_PA, 0x1000);
    a->ipcc = baldur_audio_map(BA_IPCC_PA, 0x1000);
    if (!a->mutex || !a->ipcc) return adspFailed(StSmp2p, -12);
    const int rc = allocate(BA_SMP2P_OUT, QCOM_SMP2P_ITEM_BYTES);
    uint32_t size = 0;
    volatile uint8_t *out = rc ? nullptr : item(BA_SMP2P_OUT, &size);
    if (!out || size < QCOM_SMP2P_ITEM_BYTES) return adspFailed(StSmp2p, rc ? rc : -5);
    qcom_smp2p_init_out(&a->state, reinterpret_cast<volatile uint32_t *>(out), 0, BA_ADSP_PID);
    (void)qcom_smp2p_add_entry(&a->state, "master-kernel");         // Android asks the DSP to stop through it; nothing here ever does
    ring(BA_SIGNAL_SMP2P);
    native_adsp_stats[0] = StSmp2p;

    const uint64_t began = now();
    const int started = baldur_audio_dsp_start(a->stop, a->slot, a->ipcc);
    if (started > 0) {
        BA_LOG("stopped after step %u as asked, everything taken back", a->stop);
        return false;
    }
    if (started) return adspFailed(StStarted, started);
    native_adsp_stats[7] = 1;
    native_adsp_stats[0] = StStarted;
    const bool came = waitUntil(6000, 1, [] {return (a->slave & (kReady | kFatal)) != 0;});
    native_adsp_stats[8] = static_cast<int32_t>(now() - began);
    if (!came || (a->slave & kFatal)) {
        crashReason();                                              // and nothing is taken back: stopping this DSP takes the SoC down
        return adspFailed(StReady, came ? -14 : -60);
    }
    native_adsp_stats[0] = StReady;
    BA_LOG("DSP running after %d ms", native_adsp_stats[8]);
    return true;
}

bool openLink()
{
    int rc = allocate(BA_ITEM_GLINK, 32);
    if (!rc) rc = allocate(BA_ITEM_GLINK_TX, BA_GLINK_FIFO);
    uint32_t bytes = 0, size = 0;
    volatile uint32_t *d = reinterpret_cast<volatile uint32_t *>(item(BA_ITEM_GLINK, &bytes));
    volatile uint8_t *tx = item(BA_ITEM_GLINK_TX, &size);
    if (rc || !d || !tx || bytes < 32) return adspFailed(StGlink, rc ? rc : -2);
    const QcomGlinkFifo ours = {&d[1], &d[0], tx, size}, theirs = {&d[3], &d[2], nullptr, 0};
    qcom_glink_init(&a->glink, ours, theirs, ringGlink, nullptr);
    const QcomGlinkClient client = {channelState, receive};
    a->intents = static_cast<uint8_t *>(IOMallocZeroData(kIntentBytes * kIntents));
    a->glinkAt = now();
    if (a->intents) a->channel = qcom_glink_channel(&a->glink, "adsp_apps", kIntentBytes, kIntents, a->intents, &client, nullptr, 0);
    if (!a->channel) return adspFailed(StGlink, -12);
    baldur_sensors_link(&a->glink, wake);                           // before the first poll: the DSP opens its channels at once
    native_adsp_stats[0] = StGlink;
    if (!waitUntil(60000, 1, [] {return a->channel->up || (a->slave & kFatal);}) || !a->channel->up) return adspFailed(StChannel, -60);
    native_adsp_stats[0] = StChannel;

    uint8_t b[WGPR_HEADER_BYTES];
    for (int32_t query = 1; query <= 150 && !(a->slave & kFatal); ++query) {
        native_adsp_stats[15] = query;
        if (!send(b, baldur_audio_gpr_spf_query(b, sizeof b, kPort, ++a->token), 2000)) break;
        WarAnswer r;
        const uint64_t end = now() + 100;
        for (uint64_t t = now(); t < end && nextAnswer(r, static_cast<uint32_t>(end - t), 1); t = now())
            if (r.opcode == WGPR_OP_APM_SPF_STATE && r.status == 1) {
                native_audio_stats[15] = static_cast<int32_t>(now() - a->glinkAt);
                native_adsp_stats[0] = StFramework;
                BA_LOG("DSP audio framework ready %d ms after the link", native_audio_stats[15]);
                return true;
            }
        nap(10);
    }
    return adspFailed(StFramework, -60);
}

// ---- the SMMU: the DSP's reads of the sample buffer --------------------------------------------------------------------------------

struct Smmu {
    volatile uint32_t *regs;
    uint32_t matches, banks, bankPage, bankBase;

    uint32_t match(uint32_t i) const {return regs[(0x800 + 4 * i) / 4];}
    uint32_t route(uint32_t i) const {return regs[(0xc00 + 4 * i) / 4];}
    bool open()
    {
        if (!a->smmu) a->smmu = baldur_audio_map(BA_SMMU_PA, BA_SMMU_BYTES);
        regs = a->smmu;
        if (!regs) return false;
        const uint32_t id0 = regs[0x20 / 4], id1 = regs[0x24 / 4];
        matches = id0 & 0xff;
        banks = id1 & 0xff;
        bankPage = id1 & 0x80000000u ? 0x10000 : 0x1000;
        bankBase = bankPage << (((id1 >> 28) & 7u) + 1);
        return matches && matches <= 128 && bankBase + static_cast<uint64_t>(banks) * bankPage <= BA_SMMU_BYTES;
    }
    uint32_t find(uint32_t id) const                                // the match register that takes this stream, or matches
    {
        for (uint32_t i = 0; i < matches; ++i) {
            const uint32_t m = match(i);
            if ((m & 0x80000000u) && !((id ^ m) & ~(m >> 16) & 0x7fffu)) return i;
        }
        return matches;
    }
    // Addresses pass unchanged: "bypass", or a context whose translation is off with stage 2 bypassed, as the boot loader leaves them.
    bool oneToOne(uint32_t i) const
    {
        const uint32_t s = route(i), type = (s >> 16) & 3u, bank = s & 0xffu;
        if (type == 1) return true;
        if (type || bank >= banks) return false;
        const uint32_t attribute = regs[(bankPage + 4 * bank) / 4], control = regs[(bankBase + bank * bankPage) / 4];
        return ((attribute >> 16) & 3u) == 1u && !(control & 1u);
    }
};

// The two stream groups of Android's msm-audio-ion. A stream that is matched already must be one to one; the others get a free match
// register with the route of a stream the boot loader left one to one, exactly as BaldurTouch does (its DMA works that way). Touch and
// Wi-Fi pick free registers too, without a common lock: what was written is read back, and a register lost to them is left to them.
int openStreams(bool change)
{
    static const uint32_t kStreams[2][2] = {{0x1001, 0x80}, {0x1041, 0x20}};
    static const uint16_t kLike[] = {0xb6, 0xa3, 0x60, 0x40};
    Smmu m = {};
    if (!m.open()) return -12;
    uint32_t like = m.matches;
    for (unsigned k = 0; k < sizeof kLike / sizeof kLike[0] && like == m.matches; ++k) {
        const uint32_t i = m.find(kLike[k]);
        if (i < m.matches && m.oneToOne(i)) like = i;
    }
    for (uint32_t i = 0; i < m.matches && like == m.matches; ++i)
        if ((m.match(i) & 0x80000000u) && m.oneToOne(i)) like = i;
    int written = 0;
    for (const auto &s : kStreams) {
        const uint32_t low = m.find(s[0]), high = m.find(s[0] | s[1]);
        if ((low < m.matches && !m.oneToOne(low)) || (high < m.matches && !m.oneToOne(high))) {
            const uint32_t i = low < m.matches ? low : high;
            BA_LOG("smmu: stream %#x is already translated: match %u %#x -> %#x", s[0], i, m.match(i), m.route(i));
            return -1;
        }
        if (low < m.matches && high < m.matches) {
            BA_LOG("smmu: stream %#x/%#x passes already (match %u)", s[0], s[1], low);
            continue;
        }
        const bool both = low == m.matches && high == m.matches;
        const uint32_t value = 0x80000000u | (both ? s[1] << 16 | s[0] : low == m.matches ? s[0] : s[0] | s[1]);
        if (like == m.matches) {
            BA_LOG("smmu: no stream passes one to one, nothing to copy");
            return -2;
        }
        if (!change) {
            BA_LOG("smmu: stream %#x/%#x not matched; would copy match %u (%#x -> %#x)", s[0], s[1], like, m.match(like), m.route(like));
            continue;
        }
        const uint32_t route = m.route(like);
        bool ours = false;
        for (uint32_t i = 0; i < m.matches && !ours; ++i) {
            if (m.match(i) & 0x80000000u) continue;
            m.regs[(0xc00 + 4 * i) / 4] = route;                    // where to, before what
            barrier();
            m.regs[(0x800 + 4 * i) / 4] = value;
            barrier();
            ours = m.match(i) == value && m.route(i) == route;
            BA_LOG("smmu: match %u = %#x -> %#x (as match %u)%s", i, value, route, like, ours ? "" : " NOT TAKEN");
        }
        if (!ours) return -3;
        ++written;
    }
    return written;
}

// ---- the path: buffer, pins, clocks, graphs ----------------------------------------------------------------------------------------

// Android's states: playing SCK, WS and SD1 on function 1, asleep all inputs with pull-down. Our data line drives 2 mA instead of 8, so
// that a line that is wired differently than expected takes no harm; the amplifiers' feedback line is never driven.
void pins(bool on)
{
    (void)baldur_audio_pin(BA_PIN_SD0, 0, BaPullDown, 2, -1);
    static const unsigned kPins[3] = {BA_PIN_SCK, BA_PIN_WS, BA_PIN_SD1};
    for (unsigned pin : kPins)
        if (!baldur_audio_pin(pin, on ? 1 : 0, on ? BaPullNone : BaPullDown, on && pin != BA_PIN_SD1 ? 8 : 2, -1))
            BA_LOG("pin %u does not take its setting", pin);
}

// Votes and the bit clock at the DSP's resource manager. Refusals are only noted: the I2S endpoint may vote for itself. What was not given is not given back.
void clocks(bool on, uint32_t hz)
{
    uint8_t b[WGPR_MAX_PACKET];
    const uint32_t op = on ? WAR_OP_PRM_REQUEST : WAR_OP_PRM_RELEASE;
    int32_t refused = 0;
    if (on) {
        if (!command(b, baldur_audio_ar_prm_vote(b, sizeof b, WAR_PRM_IID, ++a->token, WAR_HW_MACRO, 1), op)) refused |= 1;
        if (!command(b, baldur_audio_ar_prm_vote(b, sizeof b, WAR_PRM_IID, ++a->token, WAR_HW_DCODEC, 1), op)) refused |= 2;
        if (!command(b, baldur_audio_ar_prm_clock(b, sizeof b, WAR_PRM_IID, ++a->token, WAR_CLK_PRI_MI2S_IBIT, hz, WAR_CLK_ATTR_COUPLE_NO), op))
            refused |= 4;
    } else {
        if (a->granted & 4) (void)command(b, baldur_audio_ar_prm_clock(b, sizeof b, WAR_PRM_IID, ++a->token, WAR_CLK_PRI_MI2S_IBIT, 0, 0), op);
        if (a->granted & 2) (void)command(b, baldur_audio_ar_prm_vote(b, sizeof b, WAR_PRM_IID, ++a->token, WAR_HW_DCODEC, 0), op);
        if (a->granted & 1) (void)command(b, baldur_audio_ar_prm_vote(b, sizeof b, WAR_PRM_IID, ++a->token, WAR_HW_MACRO, 0), op);
    }
    a->granted = on ? 7 & ~refused : 0;
    native_audio_stats[11] = refused;
    BA_LOG("DSP clocks %s: bit clock %u Hz, refused %#x", on ? "on" : "off", hz, refused);
}

// The speaker's graph first; when going down the stream's.
bool graphs(uint32_t opcode)
{
    uint8_t b[WGPR_MAX_PACKET];
    const bool down = opcode == WAR_OP_GRAPH_STOP || opcode == WAR_OP_GRAPH_CLOSE;
    const uint32_t first = down ? WAR_SG_PLAY : WAR_SG_SPEAKER, second = down ? WAR_SG_SPEAKER : WAR_SG_PLAY;
    const bool one = command(b, baldur_audio_ar_graph_command(b, sizeof b, kPort, ++a->token, opcode, first), opcode);
    const bool two = command(b, baldur_audio_ar_graph_command(b, sizeof b, kPort, ++a->token, opcode, second), opcode);
    return one && two;
}

void closePath()                                                    // with the stream stopped
{
    (void)graphs(WAR_OP_GRAPH_CLOSE);
    clocks(false, 0);
    pins(false);
    a->open = 0;                                                    // whoever sees it may stop the machine
}

// What a sleep takes away and gives back. The DSP keeps its handle of the buffer.
bool raisePath()
{
    static const WarFormat kStream = {kRate, 16, 2}, kWire = {kRate, 32, 2};        // 32-bit slots: 3.072 MHz, what the profile sets
    static const WarI2s kI2s = {WAR_I2S_PRIMARY, WAR_I2S_SD1, WAR_WS_INTERNAL};
    pins(true);
    native_audio_stats[0] = AuPins;
    clocks(true, kRate * 2 * 32);
    native_audio_stats[0] = AuClocks;

    uint8_t b[WGPR_MAX_PACKET];
    int32_t refused = 0;
    if (!command(b, baldur_audio_ar_open_speaker_device(b, sizeof b, kPort, ++a->token), WAR_OP_GRAPH_OPEN)) refused = 1;
    else if (!command(b, baldur_audio_ar_config_speaker_device(b, sizeof b, kPort, ++a->token, &kWire, &kI2s), WAR_OP_SET_CFG)) refused = 2;
    else if (!command(b, baldur_audio_ar_open_playback_stream(b, sizeof b, kPort, ++a->token), WAR_OP_GRAPH_OPEN)) refused = 4;
    else if (!command(b, baldur_audio_ar_config_playback_stream(b, sizeof b, kPort, ++a->token, &kStream, &kWire), WAR_OP_SET_CFG)) refused = 8;
    else if (!command(b, baldur_audio_ar_config_playback_shmem(b, sizeof b, kPort, ++a->token, &kStream), WAR_OP_SET_CFG)) refused = 16;
    else if (!a->handle && !command(b, baldur_audio_ar_map(b, sizeof b, kPort, ++a->token, a->samplesForDsp, BA_DMA_BYTES), WAR_OP_MEM_MAP)) refused = 32;
    native_audio_stats[8] = refused;
    BA_LOG("DSP graph %s (step %#x), sample buffer %#llx handle %#x", refused ? "REFUSED" : "open", refused, a->samplesForDsp, a->handle);
    if (!refused) {
        native_audio_stats[0] = AuMapped;
        a->open = 1;
        return true;
    }
    const int32_t status = native_audio_stats[1];
    closePath();
    return audioFailed(AuGraphs, status);
}

bool openPath()
{
    const int smmu = openStreams(true);
    native_audio_stats[9] = smmu;
    if (smmu < 0) return audioFailed(AuSmmu, smmu);
    a->samples = baldur_audio_map(BA_DMA_PA, BA_DMA_BYTES);
    if (!a->samples) return audioFailed(AuSmmu, -12);
    for (uint32_t i = 0; i < BA_DMA_BYTES / 4; ++i) a->samples[i] = 0;
    barrier();
    native_audio_pa = BA_DMA_PA;
    a->samplesForDsp = BA_DMA_PA | static_cast<uint64_t>(BA_DSP_STREAM) << 32;
    native_audio_stats[0] = AuSmmu;
    return raisePath();
}

// ---- the stream --------------------------------------------------------------------------------------------------------------------

uint64_t framesNow()                                                // the frame of the time line that plays at this moment
{
    const uint64_t host = mach_absolute_time(), t = host > a->anchor ? host - a->anchor : 0;
    return t / a->hz * kRate + t % a->hz * kRate / a->hz;
}

// 1 kHz, 48 samples a cycle, -12 dBFS.
int16_t toneSample(uint32_t period, uint32_t i)
{
    static const int16_t kQuarter[13] = {0, 1074, 2130, 3150, 4116, 5011, 5820, 6530, 7128, 7604, 7951, 8161, 8231};
    const uint32_t k = i % 48, half = k % 24;
    const int32_t v = (k < 24 ? 1 : -1) * kQuarter[half <= 12 ? half : 24 - half];
    const uint32_t place = period % (kTonePeriods / 2);             // each side fades in and out over 10 ms
    const int32_t gain = static_cast<int32_t>(!place ? i : place == kTonePeriods / 2 - 1 ? kPeriod - 1 - i : kPeriod);
    return static_cast<int16_t>(v * gain / static_cast<int32_t>(kPeriod));
}

// Frames nobody is going to take leave the ring: the plug-in adds to what is there, so they would come back as an echo one turn (1.4 s)
// later.
void forget(uint64_t from, uint64_t to)
{
    __atomic_store_n(&a->page->out_consumed, to, __ATOMIC_SEQ_CST);
    barrier();
    for (uint64_t t = from; t < to && t - from < kRingFrames; ++t) a->frame[t & (kRingFrames - 1)] = 0;
}

// Period next: out of the ring, through the filter, into a slot, to the DSP. Every frame taken is cleared, so what the audio server
// does not write in time plays as silence. While warm the DSP gets zeros whatever the ring holds. The slots go round in the order of
// sending, not by period number: a resynchronisation must not hit one that is still queued.
bool submit()
{
    ShengAudioControl *c = a->page;
    const uint64_t n = a->next, end = (n + 1) * kPeriod;
    const uint32_t slot = a->written % kSlots, at = static_cast<uint32_t>(n * kPeriod) & (kRingFrames - 1);
    volatile uint32_t *to = a->samples + slot * kPeriod;
    uint32_t peak = 0;
    bool hole = false;
    __atomic_store_n(&c->out_consumed, end, __ATOMIC_SEQ_CST);      // first: a writer that comes late now leaves these frames alone
    barrier();
    const uint32_t tone = a->toneLeft;
    // The correction belongs in front of the plug-in's limiter; when the plug-in says it did it there, it is not done twice.
    const bool tuned = gEffect && !(__atomic_load_n(&c->state, __ATOMIC_ACQUIRE) & ShengAudioOutputShaped);
    const bool turned = baldur_panel_turn() == 270;                 // the tablet is held the other way round: left is right
    for (uint32_t i = 0; i < kPeriod; ++i) {
        uint32_t *f = &a->frame[(at + i) & (kRingFrames - 1)];
        const uint32_t v = *f;
        *f = 0;
        int16_t left = static_cast<int16_t>(v & 0xffff), right = static_cast<int16_t>(v >> 16);
        const uint32_t loudLeft = static_cast<uint32_t>(left < 0 ? -left : left), loudRight = static_cast<uint32_t>(right < 0 ? -right : right);
        if (loudLeft > peak) peak = loudLeft;
        if (loudRight > peak) peak = loudRight;
        if (v && a->silent >= 64 && a->silent < kRate / 10) hole = true;                // between two sounds, 1.3 to 100 ms
        a->silent = v ? 0 : a->silent < kRate ? a->silent + 1 : kRate;
        if (tone) {
            const uint32_t period = kTonePeriods - tone;
            left = period < kTonePeriods / 2 ? toneSample(period, i) : 0;
            right = period < kTonePeriods / 2 ? 0 : toneSample(period, i);
        }
        if (a->warm) {
            to[i] = 0;
            continue;
        }
        if (turned) {
            const int16_t other = left;
            left = right;
            right = other;
        }
        left = baldur_speaker(&a->filter[0], left, tuned);
        right = baldur_speaker(&a->filter[1], right, tuned);
        to[i] = static_cast<uint16_t>(left) | static_cast<uint32_t>(static_cast<uint16_t>(right)) << 16;
    }
    barrier();
    if (tone) a->toneLeft = tone - 1;
    if (hole) c->out_holes = c->out_holes + 1;
    if ((__atomic_load_n(&a->want, __ATOMIC_ACQUIRE) & ShengAudioOutputRunning) && c->out_written < end &&
        mach_absolute_time() - c->out_written_host < a->hz / 10) c->out_late = c->out_late + 1;
    if (peak > static_cast<uint32_t>(native_audio_service[7] & 0xffff)) native_audio_service[7] = static_cast<int32_t>(peak > 0x7fff ? 0x7fff : peak);

    uint8_t b[WGPR_MAX_PACKET];
    const uint32_t length = baldur_audio_ar_write(b, sizeof b, kPort, a->written, a->samplesForDsp + slot * kPeriodBytes, a->handle, kPeriodBytes);
    if (!send(b, length, kWriteMs)) return false;
    native_audio_stats[4] = native_audio_stats[4] + 1;
    ++a->written;
    ++a->sent;
    ++a->next;
    ++a->inFlight;
    return true;
}

// Once the queue has settled, the distance between the next period and the play position is measured; the audio server gets it as its lead
// (plus two periods). Later a distance that moved by more than three periods means the two clocks parted: the numbering is set back.
void follow()
{
    if (a->warm || a->done < a->settled + 2 * kInFlight) return;
    const int64_t playing = static_cast<int64_t>(framesNow()), distance = static_cast<int64_t>(a->next * kPeriod) - playing;
    if (!a->measured) {
        const int64_t lead = distance + 2 * kPeriod;
        a->measured = true;
        a->distance = distance;
        native_audio_sync[4] = static_cast<int32_t>(distance);
        a->page->lead_frames = static_cast<uint32_t>(lead < kLead ? kLead : lead > kLeadMost ? kLeadMost : lead);
        return;
    }
    const int64_t drift = distance - a->distance;
    if (drift < native_audio_sync[1]) native_audio_sync[1] = static_cast<int32_t>(drift);
    if (drift > native_audio_sync[2]) native_audio_sync[2] = static_cast<int32_t>(drift);
    if (drift <= 3 * kPeriod && drift >= -3 * static_cast<int64_t>(kPeriod)) return;
    const uint64_t next = static_cast<uint64_t>(playing + a->distance + kPeriod / 2) / kPeriod;
    forget(a->next * kPeriod, next * kPeriod);
    a->first += next - a->next;                                     // the difference to done stays a count of periods
    a->done += next - a->next;
    a->settled += next - a->next;
    a->next = next;
    native_audio_sync[0] = native_audio_sync[0] + 1;
}

// The DSP has played a period. The token says which: one of an earlier run does not count, and one that overtakes a lost answer counts for
// both.
void returned(const WarAnswer &r)
{
    const uint32_t age = a->written - r.token;                      // 1: the period sent last
    if (!a->running) return;                                        // the last ones of a run that has been stopped
    if (!age || age > a->inFlight) {++a->strays; return;}
    a->done += a->inFlight - (age - 1);
    a->inFlight = age - 1;
    a->returnedAt = now();
    native_audio_stats[5] = native_audio_stats[5] + 1;
    if (r.status) native_audio_stats[1] = static_cast<int32_t>(r.status);
    a->page->out_frames = (a->done - a->first) * kPeriod;
    follow();
}

bool healthy()
{
    a->checkedAt = now();
    ++a->checks;
    if (a->slave & kFatal) {a->why = "the DSP crashed"; return false;}
    if (!a->powered) return true;
    const unsigned bad = baldur_audio_amp_check();
    if (!bad) return true;
    if (bad & BA_AMP_FAULTS) a->broken = true;
    a->why = bad & BA_AMP_FAULTS ? "an amplifier reports a fault" : "the I2S clock is gone";
    return false;
}
bool tick()
{
    if (now() - a->checkedAt >= kCheckMs && !healthy()) return false;
    if (now() - a->returnedAt <= kStallMs) return true;
    a->why = "the DSP plays nothing";
    return false;
}

// Keeps periods queued for up to ms, or until there is what until asks for. False on any trouble: the caller mutes.
bool pump(uint32_t ms, uint32_t queued, bool (*until)() = nullptr)
{
    const uint64_t end = now() + ms;
    while (now() < end) {
        if (until && until()) return true;
        if (!tick()) return false;
        if (a->inFlight < queued) {
            if (submit()) continue;
            a->why = "a period could not be sent";
            return false;
        }
        WarAnswer r;
        if (!nextAnswer(r, 20, 2)) continue;
        if (r.opcode == WAR_OP_WRITE_DONE) returned(r);
        else if (r.opcode == WGPR_OP_BASIC_RESULT && r.status && r.result_opcode == WAR_OP_WRITE) {
            native_audio_stats[1] = static_cast<int32_t>(r.status);
            a->why = "the DSP refuses a period";
            return false;
        }
    }
    return !until || until();
}

bool told() {return a->starts <= 12 || !(a->starts % 32);}          // the log is 512 KiB and system sounds are many

// Amplifiers first, then the graph; afterwards nothing is left in the ring.
void halt(const char *how)
{
    if (a->powered) (void)baldur_audio_amp_power(BaAmpDown);
    if (a->broken) baldur_audio_amp_reset_low();
    a->powered = 0;
    a->running = a->warm = false;
    __atomic_store_n(&a->page->out_consumed, kCleaning, __ATOMIC_SEQ_CST);
    (void)graphs(WAR_OP_GRAPH_STOP);
    drain();
    a->inFlight = a->toneLeft = 0;
    __atomic_and_fetch(&a->page->state, ~static_cast<uint32_t>(ShengAudioOutputRunning), __ATOMIC_ACQ_REL);
    IOSleep(20);                                                    // a writer that saw the old number is done by now
    memset(a->frame, 0, kRingFrames * 4);
    __atomic_store_n(&a->page->out_consumed, kNobody, __ATOMIC_SEQ_CST);
    if (a->why || told())
        BA_LOG("run %u %s%s%s: %llu ms, %u periods, %u checks, peak %d, late %u, holes %u, dropped %u, resynced %d, strays %u, lead %u, sound %u%s", a->starts,
               how, a->why ? ": " : "", a->why ? a->why : "", now() - a->startedAt, a->sent, a->checks, native_audio_service[7] & 0xffff,
               a->page->out_late - a->before[0], a->page->out_holes - a->before[1], a->page->late_drops - a->before[2],
               native_audio_sync[0] - static_cast<int32_t>(a->before[3]), a->strays, a->page->lead_frames,
               gEffect, __atomic_load_n(&a->page->state, __ATOMIC_ACQUIRE) & ShengAudioOutputShaped ? " (by the plug-in)" : "");
}
bool fail()
{
    halt("ABORTED");
    if (!a->broken) ++a->stalls;
    a->failed = a->generation;
    a->retryAt = !a->broken && a->stalls < kMaxStalls ? now() + kRetryMs : 0;
    if (a->broken) BA_LOG("speakers off until the next boot");
    else if (a->stalls == kMaxStalls) BA_LOG("third abort: from now on without the amplifiers");
    return false;
}

void stop()
{
    a->warm = true;
    a->why = nullptr;
    if (!pump(80, kInFlight)) {(void)fail(); return;}
    halt("ended");
}

bool start()
{
    a->startedAt = now();
    a->why = nullptr;
    a->dry = a->level == 3 || a->loaded != 3 || a->broken || a->quiet || a->stalls >= kMaxStalls;
    ++a->starts;
    a->sent = a->checks = a->strays = 0;
    a->silent = kRate;
    a->before[0] = a->page->out_late;
    a->before[1] = a->page->out_holes;
    a->before[2] = a->page->late_drops;
    a->before[3] = static_cast<uint32_t>(native_audio_sync[0]);
    a->retryAt = 0;
    a->noted = a->measured = false;
    baldur_audio_brief = !told();
    bzero(a->filter, sizeof a->filter);
    drain();
    if (__atomic_load_n(&a->page->out_consumed, __ATOMIC_ACQUIRE) == kNobody)       // from here on the audio server may fill the ring
        __atomic_store_n(&a->page->out_consumed, framesNow(), __ATOMIC_SEQ_CST);
    if (!graphs(WAR_OP_GRAPH_PREPARE) || !graphs(WAR_OP_GRAPH_START)) {
        a->why = "the DSP does not start the graph";
        return fail();
    }
    a->next = a->done = a->first = (framesNow() + kPeriod - 1) / kPeriod;
    forget(__atomic_load_n(&a->page->out_consumed, __ATOMIC_ACQUIRE), a->next * kPeriod);
    a->settled = kNobody >> 1;
    a->inFlight = 0;
    a->powered = 0;
    a->page->out_frames = 0;
    a->warm = a->running = true;
    a->returnedAt = a->checkedAt = now();
    __atomic_or_fetch(&a->page->state, ShengAudioOutputRunning, __ATOMIC_ACQ_REL);

    // The clock is proven to run: zeros came back. Then power, zeros again, a full queue, the mutes.
    if (!pump(150, kLadder, [] {return a->done > a->first + 1;})) {
        if (!a->why) a->why = "no period came back";
        return fail();
    }
    if (!a->dry) {
        a->powered = baldur_audio_amp_power(BaAmpOn);
        if (a->powered != 3) {
            a->broken = true;
            a->why = "an amplifier does not come on";
            return fail();
        }
        if (!healthy()) return fail();
        a->mark = a->next;
        if (!pump(200, kLadder, [] {return a->done > a->mark;})) {      // one that was sent after the power-up has been played
            if (!a->why) a->why = "the stream stands still";
            return fail();
        }
        while (a->inFlight < kLadder) {
            if (tick() && submit()) continue;
            if (!a->why) a->why = "a period could not be sent";
            return fail();
        }
        if (!healthy()) return fail();
        if (__atomic_load_n(&a->quiet, __ATOMIC_ACQUIRE)) {         // macOS goes to sleep just now: no fault of anybody's, again when it is back
            halt("gave way to macOS's sleep");
            a->retryAt = now();
            return false;
        }
        if (baldur_audio_amp_power(BaAmpUnmute) != 3) {
            a->broken = true;
            a->why = "an amplifier does not unmute";
            return fail();
        }
        if (!healthy()) return fail();
    }
    a->warm = false;
    a->settled = a->next;
    native_audio_stats[0] = AuPlayed;
    if (told())
        BA_LOG("run %u %s after %llu ms: period %llu, %llu came back", a->starts, a->dry ? "running WITHOUT amplifiers" : "playing",
               now() - a->startedAt, a->next, a->done - a->first);
    return true;
}

// ---- the service -------------------------------------------------------------------------------------------------------------------

IOBufferMemoryDescriptor *shared(uint32_t bytes)
{
    IOBufferMemoryDescriptor *m = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
        static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryKernelUserShared), round_page(bytes), PAGE_SIZE);
    if (m) memset(m->getBytesNoCopy(), 0, m->getCapacity());
    return m;
}

// The control page and the ring.
bool prepare()
{
    a->control = shared(4096);
    a->ring = shared(kRingFrames * 4);
    if (!a->control || !a->ring) return false;
    ShengAudioControl *c = a->page = static_cast<ShengAudioControl *>(a->control->getBytesNoCopy());
    a->frame = static_cast<uint32_t *>(a->ring->getBytesNoCopy());
    mach_timebase_info_data_t base;
    clock_timebase_info(&base);
    a->hz = 1000000000ull * base.denom / base.numer;                // 24 MHz: this kernel scales the 19.2 MHz counter
    a->anchor = mach_absolute_time();
    native_audio_sync[1] = 0x7fffffff;
    native_audio_sync[2] = -0x7fffffff;
    c->rate = kRate;
    c->out_channels = 2;
    c->in_channels = 0;
    c->period_frames = kPeriod;
    c->ring_frames = kRingFrames;
    c->effects_mode = gEffect;
    c->zero_period_frames = kRingFrames;
    c->lead_frames = kLead;
    c->ticks_per_frame_q32 = (a->hz << 32) / kRate;
    c->out_anchor_host = a->anchor;
    c->in_anchor_host = a->anchor;
    c->out_consumed = kNobody;
    baldur_mic_prepare(c, a->anchor, a->hz);
    baldur_monitor_prepare(c, a->anchor, a->hz);
    c->version = SHENG_AUDIO_VERSION;
    __atomic_store_n(&c->magic, SHENG_AUDIO_MAGIC, __ATOMIC_RELEASE);
    return true;
}

// The class the plug-in waits for: when it appears, macOS gets its "Speaker". Only once there is something to hear.
bool publish()
{
    __atomic_store_n(&a->published, 1u, __ATOMIC_RELEASE);
    void *loading = OSMetaClass::preModLoad(g_kernel_kmod_info.name);
    if (!loading) return false;
    native_audio_service_static_init();
    if (OSMetaClass::postModLoad(loading)) return false;
    sheng_audio_service_start();
    BA_LOG("service for the plug-in published: %d (1 is good), clock %llu Hz, lead %u frames", native_audio_service[0], a->hz, kLead);
    return native_audio_service[0] == 1;
}

// After a sleep. The microphones' block runs on clocks that are asked for here: without them they stay at rest.
bool comeBack()
{
    if (now() < a->raiseAt) return false;
    if (!raisePath()) {
        a->patience = !a->patience ? kRetryMs : a->patience < 64000 ? 2 * a->patience : a->patience;
        a->raiseAt = now() + a->patience;
        return false;
    }
    a->raiseAt = a->patience = 0;
    native_audio_stats[0] = AuServing;
    if (!(native_audio_stats[11] & 3)) (void)baldur_mic_rest(false);
    return true;
}

void serve()
{
    native_audio_stats[0] = AuServing;
    __atomic_or_fetch(&a->page->state, ShengAudioOutputReady, __ATOMIC_ACQ_REL);
    __atomic_store_n(&a->serving, 1u, __ATOMIC_RELEASE);
    BA_LOG("ready for sound (%s)", a->level == 3 || a->loaded != 3 ? "WITHOUT amplifiers" : "both amplifiers");
    baldur_mic_serving(true, !(native_audio_stats[11] & 3));
    baldur_monitor_serving(a->samples, a->samplesForDsp, a->handle);
    while (!(a->slave & kFatal)) {
        const uint32_t generation = __atomic_load_n(&a->generation, __ATOMIC_ACQUIRE);
        if (const uint32_t quiet = __atomic_load_n(&a->quiet, __ATOMIC_ACQUIRE)) {      // macOS goes down: nothing is played any more
            if (a->running) stop();
            if (quiet == kSleeps && a->open && __atomic_load_n(&gGiveBack, __ATOMIC_RELAXED) && baldur_mic_rest(true)) closePath();
            nap(250);                                               // the microphones ring when they are off
            drain();
            continue;
        }
        if (!a->open && !comeBack()) {
            nap(250);
            drain();
            continue;
        }
        if (__atomic_load_n(&a->want, __ATOMIC_ACQUIRE) & ShengAudioOutputRunning) {
            a->stopAt = 0;
            if (!a->running && (generation != a->failed || (a->retryAt && now() >= a->retryAt))) {
                if (!start()) a->failed = generation;
            }
        } else if (a->running && !a->stopAt) {
            a->stopAt = now() + kKeepMs;                            // powering up again would cut the next sound's beginning
        } else if (a->running && now() >= a->stopAt) {
            a->stopAt = 0;
            stop();
        }
        if (!a->running) {
            nap(a->retryAt ? 100 : 250);
            drain();
            continue;
        }
        if (!pump(20, kInFlight)) (void)fail();
        if (a->running && !a->noted && a->starts <= 3 && now() - a->startedAt > 3000) {
            a->noted = true;
            if (!a->dry) baldur_audio_amp_note();
        }
    }
    __atomic_store_n(&a->serving, 0u, __ATOMIC_RELEASE);
    baldur_mic_serving(false, false);
    baldur_monitor_gone();
    if (a->running) {
        a->why = "the DSP crashed";
        (void)fail();
    }
    baldur_audio_amp_reset_low();
}

// Before power off and restart: the thread sends zeros, mutes and powers down (0.15 s), then the amplifiers go into reset.
IOReturn powerEvent(void *, void *, UInt32 type, IOService *, void *, vm_size_t)
{
    if (type == kIOMessageSystemWillPowerOff || type == kIOMessageSystemWillRestart) {
        __atomic_store_n(&a->quiet, kGoesDown, __ATOMIC_RELEASE);
        wake();
        for (unsigned i = 0; i < 60 && a->powered; ++i) IOSleep(5);
        baldur_mic_quiet();
        baldur_monitor_quiet(true);
        baldur_audio_quiesce();
    } else if (type == kIOMessageSystemWillSleep) {                 // baldur-sleep: no amplifier stays on while nobody feeds it
        __atomic_store_n(&a->quiet, kSleeps, __ATOMIC_RELEASE);
        wake();
        for (unsigned i = 0; i < 60 && a->powered; ++i) IOSleep(5);
        baldur_monitor_quiet(true);
        for (unsigned i = 0; i < 100 && a->open && a->serving && __atomic_load_n(&gGiveBack, __ATOMIC_RELAXED); ++i) IOSleep(5);     // the DSP holds the chip's main supply as long as it holds clocks for us
    } else if (type == kIOMessageSystemWillNotSleep || type == kIOMessageSystemHasPoweredOn) {
        __atomic_store_n(&a->quiet, 0u, __ATOMIC_RELEASE);
        baldur_monitor_quiet(false);
        wake();
    }
    return kIOReturnUnsupported;
}

// ---- the thread --------------------------------------------------------------------------------------------------------------------

void look()
{
    const bool smem = survey();
    const int firmware = baldur_audio_dsp_look(a->slot);
    const unsigned amps = baldur_audio_amp_probe();
    const unsigned profiles = amps ? baldur_audio_amp_profile(baldur_audio_acf, baldur_audio_acf_len, a->quieter) : 0;
    baldur_audio_amp_reset_low();
    native_audio_stats[9] = openStreams(false);
    native_audio_stats[0] = AuLooked;
    BA_LOG("looked: shared memory %s, firmware %d (0 is good), amplifiers %#x (3 is both), profiles %#x; nothing started", smem ? "ok" : "NOT OK",
           firmware, amps, profiles);
}

void bringUp()
{
    if (!prepare()) {
        BA_LOG("no memory for the ring");
        return;
    }
    (void)registerPrioritySleepWakeInterest(&powerEvent, nullptr);
    if (!survey()) return;
    if (native_adsp_stats[3] > 0) {
        BA_LOG("somebody already runs the DSP (state %#x): left alone", a->slave);
        return;
    }
    const unsigned amps = baldur_audio_amp_probe();
    native_audio_stats[0] = AuAmplifiers;
    if (amps != 3) BA_LOG("only amplifiers %#x of 3 answer: going on without sound", amps);
    const bool ran = startDsp() && a->stop != 3 && openLink() && a->stop != 4;
    if (ran && amps == 3 && a->level == 2 && baldur_audio_amp_profile(baldur_audio_acf, baldur_audio_acf_len, a->quieter) == 3) {
        a->loaded = baldur_audio_amp_power(BaAmpLoad);              // powered down and muted: needs no clock
        native_audio_stats[0] = AuProfile;
    }
    if (a->loaded != 3) baldur_audio_amp_reset_low();
    if (!ran || !openPath()) return;
    if (a->tone && start()) {
        native_audio_stats[14] = native_audio_stats[14] + 1;
        a->toneLeft = kTonePeriods;
        if (pump(kTonePeriods * 10 + 100, kInFlight)) stop();
        else (void)fail();
        BA_LOG("test tone %s", a->why ? "broken off" : a->dry ? "sent WITHOUT amplifiers" : "played: 0.5 s left, 0.5 s right");
    }
    const bool useful = a->level == 3 || (a->loaded == 3 && !a->broken);
    if (useful && publish()) {
        serve();
        return;
    }
    if (useful) BA_LOG("service not published (%d)", native_audio_service[0]);
    closePath();                                                    // the way to the wire works, but nobody would hear anything
}

void run(void *, wait_result_t)
{
    thread_set_thread_name(current_thread(), "baldur-audio");
    BA_LOG("level %u: stop %u, firmware slot %u, %u dB asked, tone %u; parameter file %u bytes", a->level, a->stop, a->slot, a->quieter, a->tone,
           baldur_audio_acf_len);
    baldur_mic_look();
    if (a->level == 1) {
        look();
    } else {
        bringUp();
        BA_LOG("no sound%s in this boot (DSP step %d, audio step %d); macOS sees %s", native_audio_stats[0] == AuPlayed ? " any more" : "",
               native_adsp_stats[0], native_audio_stats[0], native_audio_service[0] == 1 ? "a silent speaker" : "no speaker");
        while (a->channel && !(a->slave & kFatal)) {                // a running DSP keeps being listened to
            nap(250);
            drain();
        }
    }
}

}  // namespace

static int restSwitch SYSCTL_HANDLER_ARGS
{
#pragma unused(arg1, arg2)
    uint32_t wanted;
    int changed;
    const int error = baldur_switch::number(oidp, req, __atomic_load_n(&gGiveBack, __ATOMIC_RELAXED), 0, 1, &wanted, &changed);
    if (!error && changed) __atomic_store_n(&gGiveBack, wanted, __ATOMIC_RELAXED);
    return error;
}
static struct sysctl_oid gRestOid;

// The menu's switch (through the backlight's service, which takes the desktop's settings).
extern "C" bool baldur_audio_effect(uint32_t which)
{
    if (which > 3) return false;
    gEffect = which;
    if (a && a->page) __atomic_store_n(&a->page->effects_mode, which, __ATOMIC_RELEASE);
    BA_LOG("sound %u", which);
    return true;
}

extern "C" void baldur_audio_start(void)
{
    uint32_t level = 0;
    if (a || !PE_parse_boot_argn("baldur-audio", &level, sizeof level) || !level) return;
    if (level > 3) {
        BA_LOG("baldur-audio=%u is not 1, 2 or 3: off", level);
        return;
    }
    Audio *s = static_cast<Audio *>(IOMallocZero(sizeof(Audio)));
    gWaitLock = IOLockAlloc();
    if (!s || !gWaitLock) return;
    s->level = level;
    (void)PE_parse_boot_argn("baldur-adsp", &s->stop, sizeof s->stop);
    (void)PE_parse_boot_argn("baldur-audio-fw", &s->slot, sizeof s->slot);
    (void)PE_parse_boot_argn("baldur-audio-db", &s->quieter, sizeof s->quieter);
    (void)PE_parse_boot_argn("baldur-audio-tone", &s->tone, sizeof s->tone);
    uint32_t effect = gEffect;
    if (PE_parse_boot_argn("baldur-audio-effect", &effect, sizeof effect) && effect <= 3) gEffect = effect;
    BA_LOG("sound %u, speaker correction: %s", gEffect, BALDUR_TUNED ? "linked in" : "none");
    if (s->slot > 2) s->slot = 0;
    s->failed = ~0u;
    a = s;
    if (PE_parse_boot_argn("baldur-audio-rest", &gGiveBack, sizeof gGiveBack) && gGiveBack > 1) gGiveBack = 0;
    baldur_switch::publish(gRestOid, "baldur_audio_rest", restSwitch, "while macOS sleeps: 1 the audio DSP gets its graphs closed and its clocks back, 0 it keeps them",
                           baldur_switch::Who::Screen);
    baldur_mic_start(level, wake);
    baldur_monitor_start(level, wake);
    thread_t t = nullptr;
    if (kernel_thread_start(run, nullptr, &t) == KERN_SUCCESS) thread_deallocate(t);
    else BA_LOG("no thread");
}

extern "C" void baldur_audio_quiesce(void)
{
    if (!a) return;
    a->quiet = 1;
    baldur_audio_amp_reset_low();
    baldur_mic_quiesce();
}

// ---- what ShengAudioService.cpp asks for (upstream's names) -------------------------------------------------------------------------

extern "C" const ShengAudioDiag *sheng_audio_diag(void)
{
    return a && a->page ? reinterpret_cast<const ShengAudioDiag *>(reinterpret_cast<const uint8_t *>(a->page) + SHENG_AUDIO_DIAG_OFFSET) : nullptr;
}

extern "C" IOBufferMemoryDescriptor *sheng_audio_memory(uint32_t type)
{
    if (!a || !__atomic_load_n(&a->published, __ATOMIC_ACQUIRE)) return nullptr;
    IOBufferMemoryDescriptor *m = type == ShengAudioMemoryControl ? a->control : type == ShengAudioMemoryOutput ? a->ring :
                                  type == ShengAudioMemoryInput ? baldur_mic_ring() : baldur_monitor_memory(type);
    if (m) m->retain();
    return m;
}

// From the plug-in, any thread. Always accepted: after a fault the device runs on silently, which macOS takes better than a device that
// refuses to start.
extern "C" int sheng_audio_request(uint32_t selector)
{
    if (!a || !__atomic_load_n(&a->published, __ATOMIC_ACQUIRE) || selector > ShengAudioStopMonitor) return -1;
    if (selector > ShengAudioStopInput && !(selector >= ShengAudioStartMonitor && baldur_monitor_want(selector == ShengAudioStartMonitor))) return -1;
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    const uint64_t slot = __atomic_fetch_add(&native_audio_requests[16], 1, __ATOMIC_RELAXED) % 16;
    native_audio_requests[slot] = ns / 1000000 << 4 | selector;
    if (selector == ShengAudioStartOutput) {
        uint64_t nobody = kNobody;                                  // stream idle and ring clean: what is written from now on will be played
        if (__atomic_load_n(&a->serving, __ATOMIC_ACQUIRE))
            (void)__atomic_compare_exchange_n(&a->page->out_consumed, &nobody, framesNow(), false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
        __atomic_fetch_add(&a->generation, 1u, __ATOMIC_ACQ_REL);
        __atomic_or_fetch(&a->want, ShengAudioOutputRunning, __ATOMIC_ACQ_REL);
    } else if (selector == ShengAudioStopOutput) {
        __atomic_and_fetch(&a->want, ~static_cast<uint32_t>(ShengAudioOutputRunning), __ATOMIC_ACQ_REL);
    } else if (selector <= ShengAudioStopInput) {
        baldur_mic_want(selector == ShengAudioStartInput);
    }
    wake();
    return 0;
}

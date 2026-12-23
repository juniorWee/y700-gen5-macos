// SPDX-License-Identifier: BSD-2-Clause-Patent
// Sound for the monitor on the USB-C connector: from the ring the audio server's plug-in fills to the DisplayPort controller.
//
//   plug-in -> ring -> this thread -> 21 ms pieces -> audio DSP -> DisplayPort controller (package/BaldurDp/BaldurDpSound.h) -> monitor
//
// Its own thread and its own graphs beside the speakers', for the same reasons as the microphones' (BaldurAudioMic.cpp): the link to the DSP
// belongs to the speakers' thread, packets go to it through a small queue and answers come back through another. The speakers' correction,
// effect and channel swap are not applied here: a monitor has its own.
//
// Graphs, their order and the piece size are UniXNU-iceland's (drivers/xnu/bsd/dev/hakios_iceland_adsp.c, a059578, sound on a television with the
// same SoC). Its rules too: the graphs run only while macOS plays, the stream is closed before the controller's audio engine stops, and no
// vote or clock is asked for, so nothing here can take one away from the speakers.
//
// The controller sets the pace, macOS its own time line. They are compared once a second, and pieces become a few frames longer or shorter.
//
// Boot argument: baldur-dp-audio=2 (it needs baldur-audio=2 or 3 and baldur-dp=2).
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include "BaldurAudio.h"
#include "BaldurAudioBoard.h"
#include "BaldurAudioDp.h"

#define DP_LOG(format, ...) IOLog("BALDUR DpAudio: " format "\n", ##__VA_ARGS__)

namespace {

constexpr uint32_t kRate = SHENG_AUDIO_RATE, kRingFrames = SHENG_AUDIO_RING_FRAMES, kPort = 0x2003;
constexpr uint32_t kFrames = 1024, kBytes = kFrames * 4, kInFlight = 8;     // 171 ms queued: the link may rest 130 ms (amplifiers coming on)
constexpr uint32_t kLead = 14400, kLeadMost = 24000;                    // frames the audio server has to be ahead, as for the speakers
constexpr uint32_t kFade = 480, kWindow = 47, kSettle = 2 * kInFlight;  // pieces: a second; those of a start that measure nothing
constexpr int32_t kMaxSlip = 4;                                         // frames a piece: 0.4 %
constexpr int64_t kNear = 96, kLost = 1536, kNever = -(1ll << 60);
constexpr uint32_t kCommandMs = 2000, kDownMs = 250, kSilentMs = 100, kStallMs = 2000, kKeepMs = 3000, kRetryMs = 2000, kGoodMs = 60000;
constexpr uint32_t kMaxFaults = 3, kPosts = 16, kAnswers = 32;
constexpr uint64_t kNobody = ~0ull, kCleaning = kNobody - 1;            // consumed while nobody takes samples, as out_consumed
static_assert(BA_DP_DMA_OFFSET + kInFlight * kBytes <= BA_DMA_BYTES && !(kRingFrames & (kRingFrames - 1)));

struct Packet {uint32_t length; uint8_t data[WGPR_MAX_LONG_PACKET];};

struct Path {
    void (*wakeLink)(void);
    IOLock *lock;
    bool woken;

    // Between the link's owner and this thread. Each index has one writer.
    Packet post[kPosts];
    WarAnswer answer[kAnswers];
    volatile uint32_t postIn, postOut, drop, answerIn, answerOut;       // drop: posts before this one are too late to be sent
    uint64_t askAt;                                                     // the link's owner: when a long packet is tried again
    // Told by others.
    volatile uint32_t serving, dead, quiet, want, generation;
    volatile uint32_t engine, plug;                                     // the controller takes samples; the plug's number, 0: no monitor
    volatile uint32_t up, busy;                                         // up: something is open, or about to be

    ShengAudioMonitor *page;
    IOBufferMemoryDescriptor *control, *ring;
    uint32_t *frame;                                                    // left | right << 16
    uint64_t anchor, hz;                                                // kept here: the page is writable for the plug-in
    volatile uint32_t *samples;
    uint64_t samplesForDsp;
    uint32_t handle, token, plugs;

    uint32_t opened, started;                                           // bits: 1 the device's graph, 2 the stream's
    bool down, silent, running, measured, unsure;                       // unsure: a command was refused or not answered
    uint32_t written, inFlight;                                         // pieces, written counted over the whole boot
    uint64_t next, startedAt, returnedAt, idleAt, retryAt, tellAt;
    int64_t most, target;                                               // how long before its time the next piece plays, frames
    uint32_t window, row, settle, fade;
    int32_t slips, share;                                               // frames still to be slipped in this second
    uint32_t runs, faults, failed, faultPlug;
    uint32_t sent, back, bad, lost, strays, late, resyncs, peak;        // of this run
    int64_t slipped;
    int32_t status;
    const char *why;
    int16_t work[kFrames + kMaxSlip][2];
} *d;

uint64_t now()                                                          // milliseconds
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000;
}
inline void barrier() {__asm__ volatile("dsb sy" ::: "memory");}

void wake()
{
    IOLockLock(d->lock);
    d->woken = true;
    IOLockWakeup(d->lock, &d->woken, true);
    IOLockUnlock(d->lock);
}
void nap(uint32_t ms)
{
    AbsoluteTime until;
    clock_interval_to_deadline(ms, kMillisecondScale, &until);
    IOLockLock(d->lock);
    if (!d->woken) (void)IOLockSleepDeadline(d->lock, &d->woken, until, THREAD_UNINT);
    d->woken = false;
    IOLockUnlock(d->lock);
}
bool gone() {return __atomic_load_n(&d->dead, __ATOMIC_ACQUIRE);}
bool allowed() {return __atomic_load_n(&d->engine, __ATOMIC_SEQ_CST) && !__atomic_load_n(&d->quiet, __ATOMIC_SEQ_CST) && !gone();}
bool told() {return d->runs <= 6 || !(d->runs % 32);}
const char *reason() {return gone() ? "the DSP has gone" : d->quiet ? "macOS goes down or to sleep" : "the monitor, the link or the mode changes";}

// ---- to the DSP and back ---------------------------------------------------------------------------------------------------------------

bool room() {return d->postIn - __atomic_load_n(&d->postOut, __ATOMIC_ACQUIRE) < kPosts;}
bool post(const uint8_t *packet, uint32_t length)
{
    const uint32_t in = d->postIn;
    if (!length || length > sizeof d->post[0].data || !room()) return false;
    Packet *p = &d->post[in % kPosts];
    p->length = length;
    memcpy(p->data, packet, length);
    __atomic_store_n(&d->postIn, in + 1, __ATOMIC_RELEASE);
    d->wakeLink();
    return true;
}
bool pop(WarAnswer &r)
{
    const uint32_t out = d->answerOut;
    if (out == __atomic_load_n(&d->answerIn, __ATOMIC_ACQUIRE)) return false;
    r = d->answer[out % kAnswers];
    __atomic_store_n(&d->answerOut, out + 1, __ATOMIC_RELEASE);
    return true;
}
void returned(const WarAnswer &r);

enum Result {kDone, kRefused, kSilence, kCut};

// One command and its answer. On the way up it is given up soon after the controller asked for its engine back; on the way down there is little
// time, too, and less after the first silence: the picture waits for this.
Result command(const uint8_t *packet, uint32_t length, uint32_t opcode)
{
    if (gone()) return kSilence;
    const uint32_t mine = d->postIn;
    d->busy = 1;                                                        // the link is looked at every millisecond
    bool cut = false, answered = false;
    if (post(packet, length)) {
        uint64_t end = now() + (!d->down ? kCommandMs : d->silent ? kSilentMs : kDownMs);
        while (!answered && !gone() && now() < end) {
            if (!d->down && !cut && !allowed()) {
                cut = true;
                if (now() + kDownMs < end) end = now() + kDownMs;
            }
            WarAnswer r;
            if (!pop(r)) {
                nap(10);
                continue;
            }
            if (r.opcode == WAR_OP_WRITE_DONE) {
                returned(r);
                continue;
            }
            if (r.opcode != WGPR_OP_BASIC_RESULT || r.result_opcode != opcode || (r.token && r.token < d->token)) continue;     // a late one
            d->status = static_cast<int32_t>(r.status);
            answered = true;
        }
    }
    d->busy = 0;
    if (!answered || d->status) d->unsure = true;
    if (answered) return d->status ? kRefused : kDone;
    d->silent = true;
    const bool went = static_cast<int32_t>(__atomic_load_n(&d->postOut, __ATOMIC_ACQUIRE) - mine) > 0;
    __atomic_store_n(&d->drop, d->postIn, __ATOMIC_RELEASE);
    DP_LOG("no answer to %#x (%u bytes, %s)%s", opcode, length, went ? "sent" : "NOT sent: the link has no buffer of the DSP's for it", cut ? ", cut short" : "");
    return cut ? kCut : kSilence;
}
bool graph(uint32_t opcode, uint32_t which, const char *name)           // on the way down
{
    uint8_t b[WGPR_MAX_PACKET];
    const uint64_t from = now();
    const Result r = command(b, baldur_audio_ar_graph_command(b, sizeof b, kPort, ++d->token, opcode, which), opcode);
    if (r == kRefused) DP_LOG("%s: refused, %#x, after %llu ms", name, d->status, now() - from);
    else if (r == kDone && told()) DP_LOG("%s: ok, %llu ms", name, now() - from);
    return r == kDone || r == kRefused;                                 // refused: it was not open
}

// The stream first, then the device. What does not answer stays noted and is closed before it is opened again.
void closeGraphs()
{
    d->down = true;
    if ((d->started & 2) && graph(WAR_OP_GRAPH_STOP, WAR_SG_DP, "stream stop")) d->started &= ~2u;
    if ((d->opened & 2) && graph(WAR_OP_GRAPH_CLOSE, WAR_SG_DP, "stream close")) d->opened &= ~2u;
    if ((d->started & 1) && graph(WAR_OP_GRAPH_STOP, WAR_SG_DP_DEVICE, "device stop")) d->started &= ~1u;
    if ((d->opened & 1) && graph(WAR_OP_GRAPH_CLOSE, WAR_SG_DP_DEVICE, "device close")) d->opened &= ~1u;
    d->started &= d->opened;
    d->down = d->silent = false;
}
bool openGraphs()
{
    static const char *const kStep[WarDpSteps] = {
        "device open (0x4010: log, DISPLAY_PORT_RX_0)", "device log", "device log code", "device format (48 kHz, 16 bits, 2 channels, controller 0)", "device prepare", "device start",
        "stream open (0x400b, 6 modules)", "stream decoder", "stream converter", "stream channels", "stream log", "stream log code", "stream memory format", "stream volume",
        "stream prepare", "stream start"};
    if (d->unsure) {                                                    // whatever an earlier run has left; what is not open is refused, no more
        d->opened = d->started = 3;
        closeGraphs();
        d->unsure = d->opened;
    }
    for (uint32_t step = 0; step < WarDpSteps; ++step) {
        uint8_t b[WGPR_MAX_LONG_PACKET];
        uint32_t opcode = 0;
        if (!allowed()) {
            d->why = reason();
            return false;
        }
        const uint32_t length = baldur_audio_ar_dp_step(b, sizeof b, kPort, ++d->token, step, &opcode), bit = step < WarDpOpen ? 1 : 2;
        if (opcode == WAR_OP_GRAPH_OPEN) d->opened |= bit;              // also when the answer is lost: closing what is not open does no harm
        if (opcode == WAR_OP_GRAPH_START) d->started |= bit;
        const uint64_t from = now();
        const Result r = command(b, length, opcode);
        if (r == kDone) {
            if (d->runs <= 2) DP_LOG("step %u of %u, %s: ok, %llu ms", step + 1, WarDpSteps, kStep[step], now() - from);
            continue;
        }
        if (r == kRefused) DP_LOG("step %u of %u, %s: REFUSED, %#x, after %llu ms", step + 1, WarDpSteps, kStep[step], d->status, now() - from);
        else DP_LOG("step %u of %u, %s: %s", step + 1, WarDpSteps, kStep[step], r == kCut ? "cut short" : "NO ANSWER");
        d->why = r == kCut || gone() ? reason() : r == kRefused ? "the DSP refuses a step" : "the DSP does not answer a step";
        return false;
    }
    return true;
}

// ---- the time line and the ring -------------------------------------------------------------------------------------------------------

uint64_t framesNow()                                                    // the frame of the time line that plays at this moment
{
    const uint64_t host = mach_absolute_time(), t = host > d->anchor ? host - d->anchor : 0;
    return t / d->hz * kRate + t % d->hz * kRate / d->hz;
}
// Nobody writes any more, and nothing is left.
void clean()
{
    __atomic_store_n(&d->page->consumed, kCleaning, __ATOMIC_SEQ_CST);
    IOSleep(20);                                                        // a writer that saw the old number is done by now
    memset(d->frame, 0, kRingFrames * 4);
}
// The next piece begins that far ahead of now. The frames nobody is going to take leave the ring, or they would come back one turn later: the
// plug-in adds to what is there. If it has gone round already, all of them.
void jump(uint64_t from, int64_t ahead)
{
    d->next = framesNow() + static_cast<uint64_t>(ahead);
    if (d->next > from && d->next - from > kRingFrames - kLeadMost - 2 * kFrames) {
        clean();
        from = d->next = framesNow() + static_cast<uint64_t>(ahead);
    }
    __atomic_store_n(&d->page->consumed, d->next, __ATOMIC_SEQ_CST);
    barrier();
    for (uint64_t t = from; t < d->next; ++t) d->frame[t & (kRingFrames - 1)] = 0;
}

// The next piece: out of the ring, into a slot, to the DSP. As submit() of the speakers, without everything that is about speakers.
bool submit()
{
    if (!room()) return false;
    int32_t slip = 0;
    if (d->slips) {                                                     // spread over the second
        d->share += d->slips;
        slip = d->share / static_cast<int32_t>(kWindow);
        d->share -= slip * static_cast<int32_t>(kWindow);
    }
    const uint32_t take = kFrames + static_cast<uint32_t>(slip), slot = d->written % kInFlight;
    const uint64_t end = d->next + take;
    __atomic_store_n(&d->page->consumed, end, __ATOMIC_SEQ_CST);        // first: a writer that comes late now leaves these frames alone
    barrier();
    for (uint32_t i = 0; i < take; ++i) {
        uint32_t *f = &d->frame[(d->next + i) & (kRingFrames - 1)];
        const uint32_t v = *f;
        *f = 0;
        d->work[i][0] = static_cast<int16_t>(v & 0xffff);
        d->work[i][1] = static_cast<int16_t>(v >> 16);
    }
    volatile uint32_t *to = d->samples + (BA_DP_DMA_OFFSET + slot * kBytes) / 4;
    for (uint32_t i = 0; i < kFrames; ++i) {
        const uint32_t where = i * (take - 1), k = where / (kFrames - 1), part = where % (kFrames - 1);     // slip 0: exactly frame i
        int32_t x[2];
        for (unsigned c = 0; c < 2; ++c) {
            const int32_t from = d->work[k][c], next = d->work[part ? k + 1 : k][c];
            x[c] = from + (next - from) * static_cast<int32_t>(part) / static_cast<int32_t>(kFrames - 1);
            if (d->fade) x[c] = x[c] * static_cast<int32_t>(kFade - d->fade) / static_cast<int32_t>(kFade);
            const uint32_t loud = static_cast<uint32_t>(x[c] < 0 ? -x[c] : x[c]);
            if (loud > d->peak) d->peak = loud;
        }
        if (d->fade) --d->fade;
        to[i] = static_cast<uint16_t>(x[0]) | static_cast<uint32_t>(static_cast<uint16_t>(x[1])) << 16;
    }
    barrier();
    if (__atomic_load_n(&d->want, __ATOMIC_ACQUIRE) && d->page->written < end && mach_absolute_time() - d->page->written_host < d->hz / 10) d->page->late = ++d->late;
    uint8_t b[WGPR_MAX_PACKET];
    if (!post(b, baldur_audio_ar_dp_write(b, sizeof b, kPort, d->written, d->samplesForDsp + BA_DP_DMA_OFFSET + slot * kBytes, d->handle, kBytes))) return false;
    ++d->written;
    ++d->inFlight;
    ++d->sent;
    d->next = end;
    d->slipped += slip;
    return true;
}

// The next piece plays when those in the DSP's hands are through; how long before its time that is has to stay the same. It is seen when an
// answer comes, which can be late but never early: the largest of a second's tells the controller's clock from macOS's. The first one is the
// measure, and tells the audio server how far to be ahead.
void resync()
{
    jump(d->next, d->target + d->inFlight * kFrames);
    d->slips = d->share = 0;
    d->window = d->row = 0;
    d->most = kNever;
    d->fade = kFade;
    ++d->resyncs;
}
void follow()
{
    const int64_t ahead = static_cast<int64_t>(d->next) - static_cast<int64_t>(framesNow()), distance = ahead - d->inFlight * kFrames;
    // The DSP has stood still for longer than the queue lasts, or pieces have never reached it: no answer comes early.
    if (ahead < 0 || (d->measured && distance > d->target + kLost)) {
        resync();
        return;
    }
    if (d->settle) {
        --d->settle;
        return;
    }
    if (distance > d->most) d->most = distance;
    d->row = distance < d->target - kLost ? d->row + 1 : 0;
    if (++d->window < kWindow && d->row < 5) return;                    // five in a row that far behind: the DSP has stood still
    const int64_t off = d->most - d->target;
    if (off > kLost || off < -kLost) {
        resync();
        return;
    }
    d->window = d->row = 0;
    d->most = kNever;
    if (!d->measured) {
        d->measured = true;
        d->target += off;
        const int64_t lead = d->target + (kInFlight + 2) * kFrames;
        d->page->lead_frames = static_cast<uint32_t>(lead < kLead ? kLead : lead > kLeadMost ? kLeadMost : lead);
        return;
    }
    const int64_t limit = kMaxSlip * static_cast<int64_t>(kWindow);
    d->slips = static_cast<int32_t>(off <= kNear && off >= -kNear ? 0 : off > limit ? -limit : off < -limit ? limit : -off);
    d->share = 0;
}

// The DSP gives a piece back. The token says which: one of an earlier run does not count, one that overtakes a lost answer counts for both.
void returned(const WarAnswer &r)
{
    const uint32_t age = d->written - r.token;                          // 1: the one sent last
    if (!d->running) return;
    if (!age || age > d->inFlight) {
        ++d->strays;
        return;
    }
    d->lost += d->inFlight - age;
    d->inFlight = age - 1;
    ++d->back;
    if (r.status) {
        ++d->bad;
        d->status = static_cast<int32_t>(r.status);
    }
    d->returnedAt = now();
    if (!d->down) follow();
}

// ---- up and down ----------------------------------------------------------------------------------------------------------------------

void tell(const char *how)
{
    DP_LOG("run %u %s: %llu ms, %u pieces sent, %u came back, %u lost, %u with an error, %u without fresh samples, peak %u, %lld frames before their time, clock corrected by "
           "%lld frames, resynced %u, strays %u", d->runs, how, now() - d->startedAt, d->sent, d->back, d->lost, d->bad, d->late, d->peak, d->measured ? d->target : 0, d->slipped,
           d->resyncs, d->strays);
    d->peak = 0;
}

// The graphs go first, for the controller waits; then nothing is left in the ring.
void halt(const char *how)
{
    __atomic_store_n(&d->page->consumed, kCleaning, __ATOMIC_SEQ_CST);
    if (gone()) d->opened = d->started = 0;
    else closeGraphs();
    d->running = false;
    d->inFlight = 0;
    d->page->running = 0;
    __atomic_store_n(&d->up, 0u, __ATOMIC_SEQ_CST);
    if (d->opened) DP_LOG("graphs %#x did not close", d->opened);
    if (d->why || told()) {
        if (d->why) DP_LOG("run %u %s: %s", d->runs, how, d->why);
        tell(how);
    }
    clean();
    __atomic_store_n(&d->page->consumed, kNobody, __ATOMIC_SEQ_CST);
}
void fail()
{
    const bool ours = allowed();                                        // else the controller or macOS wanted it off
    halt(ours ? "ABORTED" : "ended");
    d->failed = d->generation;
    d->retryAt = 0;
    if (!ours) {
        d->failed = ~d->generation;                                     // as soon as it may run again
        return;
    }
    ++d->faults;
    if (d->faults < kMaxFaults) d->retryAt = now() + kRetryMs;
    else DP_LOG("third failure: no sound for this monitor until it is plugged in again");
}

bool start()
{
    __atomic_store_n(&d->up, 1u, __ATOMIC_SEQ_CST);                     // before the last look: the controller first asks for silence, then looks at this
    if (!allowed()) {
        __atomic_store_n(&d->up, 0u, __ATOMIC_SEQ_CST);
        return false;
    }
    ++d->runs;
    d->startedAt = now();
    d->why = nullptr;
    d->retryAt = d->idleAt = 0;
    d->sent = d->back = d->bad = d->lost = d->strays = d->late = d->resyncs = d->peak = 0;
    d->slipped = 0;
    d->target = kFrames / 2;                                            // until it is measured: an answer comes with or after its piece
    d->slips = d->share = 0;
    d->window = d->row = 0;
    d->settle = kSettle;
    d->fade = kFade;
    d->most = kNever;
    d->measured = false;
    d->page->late = 0;
    uint64_t from = __atomic_load_n(&d->page->consumed, __ATOMIC_ACQUIRE);
    if (from == kNobody) __atomic_store_n(&d->page->consumed, from = framesNow(), __ATOMIC_SEQ_CST);    // the audio server may fill the ring
    if (told()) DP_LOG("run %u: macOS plays to the monitor, the graphs are opened", d->runs);
    if (!openGraphs()) {
        fail();
        return false;
    }
    jump(from, 0);
    d->inFlight = 0;
    d->running = true;
    d->page->running = 1;
    d->returnedAt = now();
    d->tellAt = d->returnedAt + 1000;
    while (d->inFlight < kInFlight && submit()) {}
    if (told()) DP_LOG("run %u: playing after %llu ms, %u pieces queued", d->runs, now() - d->startedAt, d->inFlight);
    return true;
}

// Every few milliseconds while it runs. False: something is wrong, and why says what.
bool step()
{
    for (WarAnswer r; pop(r);) {
        if (r.opcode == WAR_OP_WRITE_DONE) returned(r);
        else if (r.opcode == WGPR_OP_BASIC_RESULT && r.result_opcode == WAR_OP_WRITE && r.status) {
            DP_LOG("the DSP refuses a piece: %#x", r.status);
            d->why = "the DSP refuses a piece";
            return false;
        }
    }
    const uint64_t t = now();
    if (t - d->returnedAt > kStallMs) {
        d->why = d->back ? "the DSP takes no more pieces" : "the DSP took no piece: the DisplayPort controller does not ask for samples";
        return false;
    }
    while (d->inFlight < kInFlight && submit()) {}
    if (t >= d->tellAt) {
        const uint64_t ran = t - d->startedAt;
        if (d->runs <= 6 || ran > 5000) tell("plays");
        d->tellAt = t + (ran < 60000 ? 10000 : ran < 600000 ? 60000 : 600000);
    }
    if (t - d->startedAt > kGoodMs) d->faults = 0;
    return true;
}

// ---- the thread -----------------------------------------------------------------------------------------------------------------------

void run(void *, wait_result_t)
{
    thread_set_thread_name(current_thread(), "baldur-dp-audio");
    while (!__atomic_load_n(&d->serving, __ATOMIC_ACQUIRE) && !gone()) nap(60000);
    while (!gone()) {
        const uint32_t generation = __atomic_load_n(&d->generation, __ATOMIC_ACQUIRE), plug = __atomic_load_n(&d->plug, __ATOMIC_ACQUIRE);
        const bool want = __atomic_load_n(&d->want, __ATOMIC_ACQUIRE);
        if (plug != d->faultPlug) {                                     // another monitor, another chance
            d->faultPlug = plug;
            d->faults = 0;
            d->failed = ~generation;
        }
        if (!d->running) {
            const bool again = generation != d->failed || (d->retryAt && now() >= d->retryAt);
            if (want && allowed() && d->faults < kMaxFaults && again && start()) continue;
            nap(want && d->retryAt ? 100 : 60000);
            continue;
        }
        if (!allowed()) {
            d->why = reason();
            fail();
            continue;
        }
        if (want) d->idleAt = 0;
        else if (!d->idleAt) d->idleAt = now() + kKeepMs;               // the next sound may follow at once
        else if (now() >= d->idleAt) {
            halt("ended");
            d->failed = ~generation;
            continue;
        }
        if (!step()) {
            fail();
            continue;
        }
        nap(5);
    }
    __atomic_store_n(&d->page->plugged, 0u, __ATOMIC_RELEASE);          // no device without the DSP
    if (d->running) {
        d->why = "the DSP has gone";
        halt("ABORTED");
    }
    __atomic_store_n(&d->up, 0u, __ATOMIC_SEQ_CST);
}

IOBufferMemoryDescriptor *shared(uint32_t bytes)
{
    IOBufferMemoryDescriptor *m = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
        static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryKernelUserShared), round_page(bytes), PAGE_SIZE);
    if (m) memset(m->getBytesNoCopy(), 0, m->getCapacity());
    return m;
}

}  // namespace

// ---- what BaldurAudio.cpp calls -------------------------------------------------------------------------------------------------------

void baldur_monitor_start(uint32_t audioLevel, void (*wakeLink)(void))
{
    uint32_t level = 0;
    if (d || !PE_parse_boot_argn("baldur-dp-audio", &level, sizeof level) || level != 2) return;
    if (audioLevel < 2) {
        DP_LOG("baldur-dp-audio=2 with baldur-audio=%u: off", audioLevel);
        return;
    }
    Path *s = static_cast<Path *>(IOMallocZero(sizeof(Path)));
    if (!s) return;
    s->lock = IOLockAlloc();
    if (!s->lock) return;
    s->wakeLink = wakeLink;
    s->control = shared(sizeof(ShengAudioMonitor));
    s->ring = shared(kRingFrames * 4);
    if (!s->control || !s->ring) {
        DP_LOG("no memory");
        return;
    }
    s->page = static_cast<ShengAudioMonitor *>(s->control->getBytesNoCopy());
    s->frame = static_cast<uint32_t *>(s->ring->getBytesNoCopy());
    s->page->consumed = kNobody;
    __atomic_store_n(&d, s, __ATOMIC_RELEASE);
    DP_LOG("waits for the DSP and a monitor");
}

void baldur_monitor_prepare(ShengAudioControl *control, uint64_t anchor, uint64_t hz)
{
    if (!d) return;
    d->anchor = anchor;
    d->hz = hz;
    d->page->rate = kRate;
    d->page->ring_frames = kRingFrames;
    d->page->lead_frames = kLead;
    d->page->ticks_per_frame_q32 = (hz << 32) / kRate;
    d->page->anchor_host = anchor;
    thread_t t = nullptr;
    if (kernel_thread_start(run, nullptr, &t) != KERN_SUCCESS) {
        DP_LOG("no thread");
        return;
    }
    thread_deallocate(t);
    __atomic_store_n(&d->page->magic, SHENG_AUDIO_MONITOR_MAGIC, __ATOMIC_RELEASE);
    __atomic_or_fetch(&control->state, ShengAudioMonitorPath, __ATOMIC_ACQ_REL);
}

void baldur_monitor_serving(volatile uint32_t *samples, uint64_t address, uint32_t handle)
{
    if (!d) return;
    d->samples = samples;
    d->samplesForDsp = address;
    d->handle = handle;
    __atomic_store_n(&d->serving, 1u, __ATOMIC_RELEASE);
    DP_LOG("the DSP serves: pieces of %u frames at %#llx, handle %#x", kFrames, address + BA_DP_DMA_OFFSET, handle);
    wake();
}
void baldur_monitor_gone(void)
{
    if (!d) return;
    __atomic_store_n(&d->dead, 1u, __ATOMIC_RELEASE);
    wake();
}

void baldur_monitor_link(QcomGlink *link, QcomGlinkChannel *channel, uint32_t slave)
{
    if (!d) return;
    if ((slave & 1u) && !d->dead) baldur_monitor_gone();                // crashed
    for (uint32_t out = d->postOut; out != __atomic_load_n(&d->postIn, __ATOMIC_ACQUIRE);) {
        const Packet *p = &d->post[out % kPosts];
        const bool dropped = static_cast<int32_t>(__atomic_load_n(&d->drop, __ATOMIC_ACQUIRE) - out) > 0;
        if (!d->dead && !dropped) {
            // The stream's OPEN is longer than the buffers the DSP offers by itself: the link asks for a larger one. Not every millisecond.
            const bool large = p->length > WGPR_MAX_PACKET;
            if (large && now() < d->askAt) return;
            if (qcom_glink_send(link, channel, p->data, p->length) == QcomGlinkAgain) {
                if (large) d->askAt = now() + 10;
                return;                                                 // the next look at the link
            }
        }
        __atomic_store_n(&d->postOut, ++out, __ATOMIC_RELEASE);
    }
}

bool baldur_monitor_answer(const WarAnswer *r)
{
    if (!d || r->dst_port != kPort) return false;
    const uint32_t in = d->answerIn;
    if (in - __atomic_load_n(&d->answerOut, __ATOMIC_ACQUIRE) < kAnswers) {
        d->answer[in % kAnswers] = *r;
        __atomic_store_n(&d->answerIn, in + 1, __ATOMIC_RELEASE);
    }
    wake();
    return true;
}

uint32_t baldur_monitor_pace(uint32_t ms)
{
    if (!d || d->dead) return ms;
    const uint32_t most = d->busy || d->postOut != d->postIn ? 1 : d->up ? 4 : 250;
    return ms < most ? ms : most;
}

void baldur_monitor_quiet(bool on)
{
    if (!d) return;
    __atomic_store_n(&d->quiet, on ? 1u : 0u, __ATOMIC_SEQ_CST);
    wake();
    for (unsigned i = 0; on && i < 60 && __atomic_load_n(&d->up, __ATOMIC_SEQ_CST); ++i) IOSleep(5);
}

bool baldur_monitor_want(bool on)
{
    if (!d) return false;
    if (on) {
        uint64_t nobody = kNobody;                                      // the ring is clean: what is written from now on will be played
        if (__atomic_load_n(&d->serving, __ATOMIC_ACQUIRE) && allowed())
            (void)__atomic_compare_exchange_n(&d->page->consumed, &nobody, framesNow(), false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
        __atomic_fetch_add(&d->generation, 1u, __ATOMIC_ACQ_REL);
    }
    __atomic_store_n(&d->want, on ? 1u : 0u, __ATOMIC_RELEASE);
    wake();
    return true;
}
IOBufferMemoryDescriptor *baldur_monitor_memory(uint32_t type)
{
    return !d ? nullptr : type == ShengAudioMemoryMonitor ? d->control : type == ShengAudioMemoryMonitorOutput ? d->ring : nullptr;
}

// ---- what BaldurDp.cpp calls, from its own thread -------------------------------------------------------------------------------------

extern "C" bool baldur_audio_dp_on(const char *name, const char *maker, uint32_t product)
{
    if (!__atomic_load_n(&d, __ATOMIC_ACQUIRE)) return false;
    if (!d->plug) {
        ShengAudioMonitor *p = d->page;                                 // plugged is 0 while these are written
        memset(p->name, 0, sizeof p->name);
        for (unsigned i = 0; i + 1 < sizeof p->name && name[i]; ++i) p->name[i] = name[i];
        for (unsigned i = 0; i < 4; ++i) p->maker[i] = i < 3 ? maker[i] : 0;
        p->product = product;
        if (!++d->plugs) ++d->plugs;
        __atomic_store_n(&d->plug, d->plugs, __ATOMIC_RELEASE);
        if (!d->dead) __atomic_store_n(&p->plugged, d->plugs, __ATOMIC_RELEASE);
        DP_LOG("monitor \"%s\": macOS gets a sound output%s", p->name, d->dead ? " no more in this boot: the DSP has gone" : d->serving ? "" : " as soon as the DSP serves");
    } else DP_LOG("the engine runs again%s", d->want ? ", the stream comes back" : "");
    __atomic_store_n(&d->engine, 1u, __ATOMIC_SEQ_CST);
    wake();
    return true;
}
extern "C" bool baldur_audio_dp_off(bool leaves, uint32_t ms)
{
    if (!__atomic_load_n(&d, __ATOMIC_ACQUIRE)) return true;
    const uint64_t from = now();
    __atomic_store_n(&d->engine, 0u, __ATOMIC_SEQ_CST);
    if (leaves) {
        __atomic_store_n(&d->page->plugged, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&d->plug, 0u, __ATOMIC_RELEASE);
    }
    wake();
    const bool ran = __atomic_load_n(&d->up, __ATOMIC_SEQ_CST);
    while (__atomic_load_n(&d->up, __ATOMIC_SEQ_CST)) {
        if (now() - from >= ms) return false;
        IOSleep(2);
    }
    if (ran || leaves) DP_LOG("%s: %s after %llu ms", leaves ? "the monitor leaves" : "the mode or the link changes", ran ? "the stream is closed" : "nothing was open", now() - from);
    return true;
}

// SPDX-License-Identifier: BSD-2-Clause-Patent
// The built-in microphones of the Y700 Gen 5: from the audio DSP's capture stream into the ring the audio server's plug-in reads.
//
//   microphones -> codec, SoundWire, TX macro (BaldurAudioMicHw.c) -> audio DSP -> 40 ms buffers -> this thread -> ring -> plug-in
//
// Its own thread, because the speakers' may not wait for it: building the way takes a quarter of a second. The link to the DSP belongs to
// the speakers' thread (BaldurAudio.cpp). Packets go to it through a small queue and answers come back through another; it calls
// baldur_mic_link whenever it looks at the link and never waits for anything here.
//
// The graphs, the order of the commands and the buffer size are IcelandAudioProbe.cpp's (zhangxucheng018/UniXNU-iceland, macOS on the same
// SoC), the packets UniXNU-sheng's. The time line is the speakers' own, so macOS sees one clock.
//
// The converters run only while a program records, plus 0.3 s in which nothing is kept. After that the codec is in reset. What was recorded
// leaves the ring and the DSP's buffers at the end of every recording. The log gets levels, never samples.
//
// Boot arguments (nothing at all happens without the first; it needs baldur-audio=2 or 3):
//   baldur-mic         1 look (the codec's reset pin, names of its supplies), 2 on
//   baldur-mic-stop    1..5: at the start go as far as supplies and reset, bus, codec, data port, decimators; hold for 2 s, take it back, no input
//   baldur-mic-test    1..30: at the start listen for that many seconds, log the levels of each, keep nothing
//   baldur-mic-bus     1: the sister board's bus setting instead of this tablet's (BaldurAudioMicHw.c)
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include "BaldurAudio.h"
#include "BaldurAudioBoard.h"
#include "BaldurAudioMic.h"
#include "BaldurAudioMicHw.h"

namespace {

constexpr uint32_t kRate = SHENG_AUDIO_RATE, kRingFrames = SHENG_AUDIO_RING_FRAMES, kPort = 0x2002;
constexpr uint32_t kFrames = 1920, kBytes = kFrames * 4, kSlots = 8;    // 40 ms of 16-bit stereo; this DSP takes no buffers under 6 KiB
constexpr uint32_t kLead = kFrames + 960;                               // a buffer is complete when its first frame is 40 ms old; 20 ms more to fetch it
constexpr uint32_t kStamp = 0x80007fff, kLine = 16;                     // see full()
constexpr uint32_t kDeaf = 4, kFade = 480;                              // buffers nobody hears: the converters settle, the mutes open
constexpr uint32_t kOpenMs = 100, kSettledMs = 300, kCheckMs = 1000, kStallMs = 500, kKeepMs = 300, kRetryMs = 1000, kGoodMs = 60000;
constexpr uint32_t kCommandMs = 2000, kHastyMs = 200, kMaxFaults = 3, kPosts = 16, kAnswers = 32;
constexpr int32_t kWindow = 25;                                         // buffers, a second
constexpr int64_t kNear = 48, kLost = 2400, kNever = 1ll << 60;         // frames: where a buffer's arrival should be; how late means "lost"
static_assert(kSlots * kBytes <= BA_MIC_DMA_BYTES && !(kBytes % 64) && !(kRingFrames & (kRingFrames - 1)));

struct Packet {uint32_t length; uint8_t data[WGPR_MAX_PACKET];};
struct Level {uint64_t squares; int64_t sum; uint32_t peak, flat;};

struct Mic {
    uint32_t level, stopAfter, test, wiring;                            // boot arguments
    void (*wakeLink)(void);
    IOLock *lock;
    bool woken;

    // Between the two threads. Each index has one writer.
    Packet post[kPosts];
    WarAnswer answer[kAnswers];
    volatile uint32_t postIn, postOut, answerIn, answerOut;
    volatile uint32_t serving, clocks, dead, quiet, want, generation, up, busy;
    volatile uint32_t rest, rested, ended;                              // rest: odd while the clocks are away, a new number each time; rested: the one the thread went down for

    ShengAudioControl *page;
    IOBufferMemoryDescriptor *ring;
    uint32_t *frame;
    uint64_t anchor, hz;
    volatile uint32_t *samples;
    uint32_t handle, token, status, opened, patience;
    bool clocked, started, running, listening, open, settled;

    // Buffers, counted over the whole boot: queued at the DSP, taken into the ring, given back by the DSP.
    uint32_t sent, taken, returned, first;
    uint64_t startedAt, onAt, takenAt, checkedAt, offAt, retryAt;
    int64_t at, least, lost;                                            // the next buffer's place on the time line; how late buffers come
    int32_t slip, slips, dc[2];                                         // the next slips buffers: a frame longer (1) or shorter (-1)
    int32_t window;
    uint32_t row, fade;
    uint32_t runs, faults, failed, early, bad, late, strays, unsent, resyncs;
    int32_t slipped;
    Level sound[2];
    int64_t cross;
    uint64_t heard;                                                     // frames in the levels
    const char *why;
    int16_t work[kFrames][2];
} *m;

uint64_t now()                                                          // milliseconds
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000;
}
inline void barrier() {__asm__ volatile("dsb sy" ::: "memory");}

void wake()
{
    IOLockLock(m->lock);
    m->woken = true;
    IOLockWakeup(m->lock, &m->woken, true);
    IOLockUnlock(m->lock);
}
void nap(uint32_t ms)
{
    AbsoluteTime until;
    clock_interval_to_deadline(ms, kMillisecondScale, &until);
    IOLockLock(m->lock);
    if (!m->woken) (void)IOLockSleepDeadline(m->lock, &m->woken, until, THREAD_UNINT);
    m->woken = false;
    IOLockUnlock(m->lock);
}
bool gone() {return __atomic_load_n(&m->dead, __ATOMIC_ACQUIRE);}
bool resting() {const uint32_t r = __atomic_load_n(&m->rest, __ATOMIC_ACQUIRE); return (r & 1) && (__atomic_load_n(&m->ended, __ATOMIC_ACQUIRE) || __atomic_load_n(&m->rested, __ATOMIC_ACQUIRE) == r);}
bool told() {return m->runs <= 12 || !(m->runs % 32);}

// ---- to the DSP and back ---------------------------------------------------------------------------------------------------------------

bool post(const uint8_t *packet, uint32_t length)
{
    const uint32_t in = m->postIn;
    if (!length || length > sizeof m->post[0].data || in - __atomic_load_n(&m->postOut, __ATOMIC_ACQUIRE) == kPosts) return false;
    Packet *p = &m->post[in % kPosts];
    p->length = length;
    memcpy(p->data, packet, length);
    __atomic_store_n(&m->postIn, in + 1, __ATOMIC_RELEASE);
    m->wakeLink();
    return true;
}
bool pop(WarAnswer &r)
{
    const uint32_t out = m->answerOut;
    if (out == __atomic_load_n(&m->answerIn, __ATOMIC_ACQUIRE)) return false;
    r = m->answer[out % kAnswers];
    __atomic_store_n(&m->answerOut, out + 1, __ATOMIC_RELEASE);
    return true;
}
void returned(const WarAnswer &r);

// One command and its answer.
bool command(const uint8_t *packet, uint32_t length, uint32_t opcode)
{
    m->status = ~0u;
    if (gone()) return false;
    m->busy = 1;                                                        // the link is looked at every millisecond
    bool answered = false;
    if (post(packet, length)) {
        const uint64_t end = now() + m->patience;
        while (!answered && !gone() && now() < end) {
            WarAnswer r;
            if (!pop(r)) {
                nap(20);
                continue;
            }
            if (r.opcode == WAR_OP_READ_DONE) {
                returned(r);
                continue;
            }
            const bool mapped = r.opcode == WAR_OP_MEM_MAP_DONE && opcode == WAR_OP_MEM_MAP;
            const bool clock = (r.opcode == WAR_OP_PRM_REQUEST_DONE && opcode == WAR_OP_PRM_REQUEST) ||
                               (r.opcode == WAR_OP_PRM_RELEASE_DONE && opcode == WAR_OP_PRM_RELEASE);
            if (!mapped && !clock && !(r.opcode == WGPR_OP_BASIC_RESULT && r.result_opcode == opcode)) continue;
            if (r.token && r.token < m->token) continue;                // a late answer to an earlier one
            if (mapped) m->handle = r.handle;
            m->status = mapped ? 0 : r.status;
            answered = true;
        }
    }
    m->busy = 0;
    if (!answered) {
        m->patience = kHastyMs;                                         // the way down asks for four more things
        BA_LOG("mic: the DSP does not answer %#x", opcode);
    } else if (m->status) BA_LOG("mic: the DSP refuses %#x: %#x", opcode, m->status);
    return answered && !m->status;
}
bool graph(uint32_t opcode, uint32_t which)
{
    uint8_t b[WGPR_MAX_PACKET];
    return command(b, baldur_audio_ar_graph_command(b, sizeof b, kPort, ++m->token, opcode, which), opcode);
}
bool clock(bool on)                                                     // of the LPASS macros; the votes for the LPASS itself are the speakers'
{
    uint8_t b[WGPR_MAX_PACKET];
    const uint32_t n = on ? baldur_audio_ar_prm_clock(b, sizeof b, WAR_PRM_IID, ++m->token, WAR_CLK_TX_CORE_MCLK, 19200000, WAR_CLK_ATTR_COUPLE_NO)
                          : baldur_audio_ar_prm_clock(b, sizeof b, WAR_PRM_IID, ++m->token, WAR_CLK_TX_CORE_MCLK, 0, 0);
    return command(b, n, on ? WAR_OP_PRM_REQUEST : WAR_OP_PRM_RELEASE);
}

// ---- the time line and the ring -------------------------------------------------------------------------------------------------------

int64_t framesNow()
{
    const uint64_t host = mach_absolute_time(), t = host > m->anchor ? host - m->anchor : 0;
    return static_cast<int64_t>(t / m->hz * kRate + t % m->hz * kRate / m->hz);
}
// Nothing of a recording stays behind, and nothing of an earlier turn of the ring can be read as new.
void forget() {memset(m->frame, 0, kRingFrames * 4);}
void silence(int64_t from, int64_t count)
{
    for (int64_t i = 0; i < count && i < kRingFrames; ++i) m->frame[static_cast<uint64_t>(from + i) & (kRingFrames - 1)] = 0;
}

// The levels of what the DSP delivered, and the samples without their direct part (first order, 30 Hz).
void measure(const volatile uint32_t *from, uint32_t frames, bool count)
{
    int32_t low[2] = {32767, 32767}, high[2] = {-32768, -32768};
    for (uint32_t i = 0; i < kFrames; ++i) {
        const uint32_t v = i < frames ? from[i] : 0;
        const int32_t x[2] = {static_cast<int16_t>(v & 0xffff), static_cast<int16_t>(v >> 16)};
        for (unsigned c = 0; c < 2; ++c) {
            if (x[c] < low[c]) low[c] = x[c];
            if (x[c] > high[c]) high[c] = x[c];
            m->dc[c] += (x[c] * 4096 - m->dc[c]) / 256;
            const int32_t y = x[c] - m->dc[c] / 4096;
            m->work[i][c] = static_cast<int16_t>(y > 32767 ? 32767 : y < -32768 ? -32768 : y);
            if (!count) continue;
            m->sound[c].squares += static_cast<uint64_t>(static_cast<int64_t>(x[c]) * x[c]);
            m->sound[c].sum += x[c];
        }
        if (count) m->cross += static_cast<int64_t>(x[0]) * x[1];
    }
    if (!count) return;
    m->heard += kFrames;
    for (unsigned c = 0; c < 2; ++c) {
        const uint32_t peak = static_cast<uint32_t>(high[c] > -low[c] ? high[c] : -low[c]);
        if (peak > m->sound[c].peak) m->sound[c].peak = peak;
        if (low[c] == high[c]) ++m->sound[c].flat;                      // not one bit moves: nothing is connected to it
    }
}

// Where the buffer that has just come belongs. Its last frame is as old as it took to get here, so the least delay of a second's buffers
// tells the DSP's clock from macOS's: when it wanders, buffers become a frame longer or shorter. Returns the frames to leave out.
uint32_t place()
{
    const int64_t late = framesNow() - (m->at + kFrames);
    if (late > kLost) {                                                 // eight in a row this late are not a hold-up: sound was lost
        if (late < m->lost) m->lost = late;
        if (++m->row > kSlots) {
            if (m->listening) silence(m->at, m->lost);
            m->at += m->lost;
            ++m->resyncs;
            m->row = m->window = 0;
            m->lost = m->least = kNever;
            m->slips = 0;
            return 0;
        }
    } else {
        m->row = 0;
        m->lost = kNever;
    }
    if (late > static_cast<int64_t>(kLead - kFrames)) ++m->late;
    if (late < -960) {                                                  // before it can have been heard: the place was too far ahead
        ++m->resyncs;
        m->window = 0;
        m->least = kNever;
        return static_cast<uint32_t>(-late < kFrames ? -late : kFrames);
    }
    if (late < m->least) m->least = late;
    if (++m->window == kWindow) {
        m->page->base_capture = static_cast<int32_t>(m->least);
        const int64_t off = m->least - kNear;
        m->slip = off > 0 ? 1 : -1;
        m->slips = off <= kNear && off >= -kNear ? 0 : off > kWindow || off < -kWindow ? kWindow : static_cast<int32_t>(off < 0 ? -off : off);
        m->window = 0;
        m->least = kNever;
    }
    return 0;
}

// The oldest buffer, into the ring.
void take(uint32_t frames)
{
    const uint32_t slot = m->taken % kSlots, n = m->taken - m->first;
    ++m->taken;
    m->takenAt = now();
    measure(m->samples + slot * kFrames, frames, n >= kDeaf);
    if (n <= kDeaf) {                                                   // the first ones only tell the time
        const int64_t start = framesNow() - (n + 1ll) * kFrames;
        if (start < m->least) m->least = start;
        if (n < kDeaf) return;
        m->at = m->least - kNear + n * static_cast<int64_t>(kFrames);
        m->least = kNever;
        m->fade = kFade;
    }
    const bool listening = __atomic_load_n(&m->want, __ATOMIC_ACQUIRE);
    if (listening != m->listening) {
        if (!listening) forget();
        m->fade = kFade;
        m->listening = listening;
    }
    const uint32_t skip = place();
    const int32_t slip = !skip && m->slips ? m->slip : 0;
    const uint32_t count = kFrames - skip + static_cast<uint32_t>(slip);
    if (slip) {
        --m->slips;
        m->slipped += slip;
    }
    if (listening)
        for (uint32_t i = 0; i < count; ++i) {
            int32_t x[2];
            if (count + skip == kFrames) {
                x[0] = m->work[skip + i][0];
                x[1] = m->work[skip + i][1];
            } else {                                                    // stretched or squeezed by one frame, straight lines between the samples
                const uint32_t where = i * (kFrames - 1), k = where / (count - 1), part = where % (count - 1);
                for (unsigned c = 0; c < 2; ++c) {
                    const int32_t a = m->work[k][c], b = m->work[k + 1 < kFrames ? k + 1 : k][c];
                    x[c] = a + (b - a) * static_cast<int32_t>(part) / static_cast<int32_t>(count - 1);
                }
            }
            if (m->fade) {
                const int32_t gain = static_cast<int32_t>(kFade - m->fade--);
                x[0] = x[0] * gain / static_cast<int32_t>(kFade);
                x[1] = x[1] * gain / static_cast<int32_t>(kFade);
            }
            m->frame[static_cast<uint64_t>(m->at + i) & (kRingFrames - 1)] =
                static_cast<uint16_t>(x[0]) | static_cast<uint32_t>(static_cast<uint16_t>(x[1])) << 16;
        }
    m->at += count;
    barrier();
    if (!listening) return;
    m->page->in_frames = m->page->in_frames + count;
    m->page->in_late = m->late;
    m->page->cap_resyncs = static_cast<int32_t>(m->resyncs);
    __atomic_store_n(&m->page->in_written, static_cast<uint64_t>(m->at), __ATOMIC_RELEASE);
}

// ---- buffers --------------------------------------------------------------------------------------------------------------------------

// The DSP's answer can be a while on its way: the speakers' thread does not look at the link while it switches the amplifiers on (0.13 s).
// So every cache line of an empty buffer begins with a value no microphone delivers. When none is left, the buffer is full, answer or not.
bool full(uint32_t slot)
{
    const volatile uint32_t *from = m->samples + slot * kFrames;
    for (uint32_t i = kFrames; i;) if (from[i -= kLine] == kStamp) return false;
    barrier();
    return true;
}
bool queue()
{
    const uint32_t slot = m->sent % kSlots;
    volatile uint32_t *to = m->samples + slot * kFrames;
    for (uint32_t i = 0; i < kFrames; i += kLine) to[i] = kStamp;
    barrier();
    uint8_t b[WGPR_MAX_PACKET];
    const uint64_t address = (BA_MIC_DMA_PA | static_cast<uint64_t>(BA_DSP_STREAM) << 32) + slot * kBytes;
    if (!post(b, baldur_audio_ar_read(b, sizeof b, kPort, m->sent, address, m->handle, kBytes))) return false;
    ++m->sent;
    return true;
}
// The DSP gives a buffer back; only then it may have it again. The address says which one. One that overtakes a lost answer counts for both.
void returned(const WarAnswer &r)
{
    const uint32_t offset = static_cast<uint32_t>(r.address) - static_cast<uint32_t>(BA_MIC_DMA_PA), slot = offset / kBytes;
    const uint32_t ahead = (slot + kSlots - m->returned % kSlots) % kSlots;
    if (offset % kBytes || slot >= kSlots || ahead >= m->sent - m->returned) {
        ++m->strays;
        return;
    }
    if (m->running && (r.status || r.bytes != kBytes)) ++m->bad;
    for (uint32_t i = 0; i <= ahead; ++i, ++m->returned) {
        if (!m->running || m->taken != m->returned) continue;
        take(i < ahead ? full(m->returned % kSlots) ? kFrames : 0 : r.status ? 0 : r.bytes < kBytes ? r.bytes / 4 : kFrames);
    }
}

// ---- up and down ----------------------------------------------------------------------------------------------------------------------

bool raise(int to)                                                      // the hardware, in steps
{
    m->up = 1;
    m->patience = kCommandMs;
    while (baldur_mic_hw_step() < to) {
        if (gone() || m->quiet) {
            m->why = m->quiet ? "macOS goes down" : "the DSP has gone";
            return false;
        }
        const int step = baldur_mic_hw_step() + 1;
        if (step == BaMicBus && !m->clocked && !(m->clocked = clock(true))) {
            m->why = "no clock for the codec's bus";
            return false;
        }
        if (baldur_mic_hw_up(step)) {
            static const char *const kWhy[] = {"", "the codec has no supply", "the codec is not on the bus", "the codec does not take its settings",
                                               "the data port does not open", "the decimators do not start", ""};
            m->why = kWhy[step];
            return false;
        }
    }
    return true;
}

// A graph that could not be closed stays noted and is closed before it is opened again.
void closeGraphs()
{
    if ((m->opened & 2) && graph(WAR_OP_GRAPH_CLOSE, WAR_SG_CAPTURE)) m->opened &= ~2u;
    if ((m->opened & 1) && graph(WAR_OP_GRAPH_CLOSE, WAR_SG_MIC)) m->opened &= ~1u;
}

void lower()                                                            // from wherever it stands
{
    const bool used = m->opened;
    if (m->started) {
        (void)graph(WAR_OP_GRAPH_STOP, WAR_SG_MIC);
        (void)graph(WAR_OP_GRAPH_STOP, WAR_SG_CAPTURE);
    }
    m->running = false;
    closeGraphs();
    for (const uint64_t end = now() + 200; m->returned != m->sent && !gone() && now() < end;) {
        WarAnswer r;
        if (!pop(r)) nap(5);
        else if (r.opcode == WAR_OP_READ_DONE) returned(r);
    }
    m->returned = m->taken = m->sent;                                   // a closed graph has none of them; one that would not close hears nothing any more
    baldur_mic_hw_down(m->clocked && !gone());
    if (m->clocked && !gone()) (void)clock(false);
    if (m->samples && used) for (uint32_t i = 0; i < kSlots * kFrames; ++i) m->samples[i] = 0;
    if (m->listening) forget();
    m->clocked = m->started = m->listening = false;
    m->up = 0;
    __atomic_and_fetch(&m->page->state, ~static_cast<uint32_t>(ShengAudioInputRunning), __ATOMIC_ACQ_REL);
}

bool build()
{
    static const WarFormat kFormat = {kRate, 16, 2};
    uint8_t b[WGPR_MAX_PACKET];
    if (!m->samples) m->samples = baldur_audio_map(BA_MIC_DMA_PA, BA_MIC_DMA_BYTES);
    if (!m->samples) return false;
    if (!m->handle && !command(b, baldur_audio_ar_map(b, sizeof b, kPort, ++m->token, BA_MIC_DMA_PA | static_cast<uint64_t>(BA_DSP_STREAM) << 32,
                                                      BA_MIC_DMA_BYTES), WAR_OP_MEM_MAP)) return false;
    closeGraphs();
    m->opened |= 1;                                                     // also when the answer is lost: closing what is not open does no harm
    if (!command(b, baldur_audio_ar_open_mic_device(b, sizeof b, kPort, ++m->token), WAR_OP_GRAPH_OPEN)) return false;
    m->opened |= 2;
    if (!command(b, baldur_audio_ar_open_capture_stream(b, sizeof b, kPort, ++m->token), WAR_OP_GRAPH_OPEN) ||
        !command(b, baldur_audio_ar_config_mic_device(b, sizeof b, kPort, ++m->token, &kFormat, 3), WAR_OP_SET_CFG) ||
        !graph(WAR_OP_GRAPH_PREPARE, WAR_SG_MIC)) return false;
    if (!raise(BaMicDecimate)) return false;
    m->onAt = now();
    if (!command(b, baldur_audio_ar_config_capture_stream(b, sizeof b, kPort, ++m->token, &kFormat), WAR_OP_SET_CFG) ||
        !graph(WAR_OP_GRAPH_PREPARE, WAR_SG_CAPTURE)) return false;
    m->started = true;
    return graph(WAR_OP_GRAPH_START, WAR_SG_CAPTURE) && graph(WAR_OP_GRAPH_START, WAR_SG_MIC);
}

int32_t decibels(uint64_t square)                                       // a mean square in 1/256: tenths of a dB below full scale
{
    if (!square) return -999;
    const unsigned n = 63u - static_cast<unsigned>(__builtin_clzll(square));
    const uint32_t part = static_cast<uint32_t>(n >= 8 ? square >> (n - 8) : square << (8 - n)) & 0xff;
    return (static_cast<int32_t>(n << 8 | part) - (38 << 8)) * 301 / 2560;
}
uint64_t root(uint64_t v)
{
    uint64_t r = 0;
    for (uint64_t bit = 1ull << 31; bit; bit >>= 1) if ((r | bit) * (r | bit) <= v) r |= bit;
    return r;
}
// "alike": 100 the same signal on both, 0 nothing in common.
void levels(const char *how)
{
    int32_t rms[2] = {-999, -999}, mean[2] = {}, alike = 0;
    if (m->heard) {
        uint64_t square[2];
        for (unsigned c = 0; c < 2; ++c) {
            mean[c] = static_cast<int32_t>(m->sound[c].sum / static_cast<int64_t>(m->heard));
            const uint64_t all = m->sound[c].squares / m->heard * 256 + m->sound[c].squares % m->heard * 256 / m->heard;
            const uint64_t direct = static_cast<uint64_t>(static_cast<int64_t>(mean[c]) * mean[c]) * 256;
            square[c] = all > direct ? all - direct : 0;
            rms[c] = decibels(square[c]);
        }
        const int64_t both = m->cross / static_cast<int64_t>(m->heard) - static_cast<int64_t>(mean[0]) * mean[1];
        const int64_t most = static_cast<int64_t>(root(square[0] / 256 * (square[1] / 256)));
        if (most) alike = static_cast<int32_t>(both * 100 / most);
    }
    BA_LOG("mic: %s: left %d dB (peak %u, dc %d, dead %u), right %d dB (peak %u, dc %d, dead %u), alike %d%%, %llu ms", how, rms[0] / 10, m->sound[0].peak,
           mean[0], m->sound[0].flat, rms[1] / 10, m->sound[1].peak, mean[1], m->sound[1].flat, alike, m->heard / (kRate / 1000));
    memset(m->sound, 0, sizeof m->sound);
    m->cross = 0;
    m->heard = 0;
}

void halt(const char *how)
{
    const uint32_t buffers = m->taken - m->first;
    const bool ran = m->running;
    lower();
    if (!m->why && !told()) return;
    BA_LOG("mic: run %u %s%s%s: %llu ms, %u buffers, early %u, bad %u, late %u, strays %u, slipped %d, resynced %u, unsent %u", m->runs, how,
           m->why ? ": " : "", m->why ? m->why : "", now() - m->startedAt, ran ? buffers : 0, m->early, m->bad, m->late, m->strays, m->slipped,
           m->resyncs, m->unsent);
    if (ran) levels("levels");
}
void fail()
{
    if (!m->why) m->why = "the DSP does not start the stream";
    halt("ABORTED");
    m->failed = m->generation;
    if (gone() || m->quiet) return;
    ++m->faults;
    m->retryAt = m->faults < kMaxFaults ? now() + kRetryMs : 0;
    if (m->faults == kMaxFaults) BA_LOG("mic: third failure: off until the next boot");
}

bool start()
{
    ++m->runs;
    m->startedAt = now();
    m->why = nullptr;
    m->retryAt = m->offAt = 0;
    m->early = m->bad = m->late = m->strays = m->resyncs = m->unsent = 0;
    m->slips = m->slipped = m->dc[0] = m->dc[1] = 0;
    m->window = m->row = m->heard = 0;
    m->least = m->lost = kNever;
    m->open = m->settled = false;
    memset(m->sound, 0, sizeof m->sound);
    m->cross = 0;
    if (!raise(BaMicPort) || !build()) {
        fail();
        return false;
    }
    m->first = m->taken = m->returned = m->sent;
    m->running = true;
    m->takenAt = m->checkedAt = now();
    __atomic_or_fetch(&m->page->state, ShengAudioInputRunning, __ATOMIC_ACQ_REL);
    if (told()) BA_LOG("mic: run %u: listening after %llu ms", m->runs, now() - m->startedAt);
    return true;
}

// Every few milliseconds while it runs. False: something is wrong, and why says what.
bool step()
{
    for (WarAnswer r; pop(r);) {
        if (r.opcode == WAR_OP_READ_DONE) returned(r);
        else if (r.opcode == WGPR_OP_BASIC_RESULT && r.result_opcode == WAR_OP_READ && r.status) {
            BA_LOG("mic: the DSP refuses a buffer: %#x", r.status);
            m->why = "the DSP refuses a buffer";
            return false;
        }
    }
    while (m->taken != m->sent && full(m->taken % kSlots)) {
        ++m->early;
        take(kFrames);
    }
    while (m->sent - m->returned < kSlots && queue()) {}
    const uint64_t t = now();
    if (!m->open && t - m->onAt >= kOpenMs) {
        if (baldur_mic_hw_up(BaMicOpen)) return false;
        m->open = true;
    }
    if (!m->settled && t - m->onAt >= kSettledMs) {
        baldur_mic_hw_settled();
        m->settled = true;
    }
    if (t - m->checkedAt >= kCheckMs) {
        m->checkedAt = t;
        if (baldur_mic_hw_check()) {
            m->why = "the codec left the bus";
            return false;
        }
    }
    if (t - m->takenAt > kStallMs) {
        m->why = "the DSP delivers nothing";
        return false;
    }
    if (t - m->startedAt > kGoodMs) m->faults = 0;
    return true;
}
bool ended() {return gone() || m->quiet;}

// ---- the thread -----------------------------------------------------------------------------------------------------------------------

// Once per boot: is the codec there? Then it goes back into reset. No bias, no converter, unless baldur-mic-stop asks for them.
bool probe()
{
    m->why = nullptr;
    const int to = m->stopAfter ? static_cast<int>(m->stopAfter) : BaMicBus;
    const bool ok = raise(to);
    if (ok && m->stopAfter) {
        BA_LOG("mic: step %d of 5 reached; holding it for 2 s", to);
        for (const uint64_t end = now() + 2000; now() < end && !ended();) nap(100);
        BA_LOG("mic: after 2 s: %s", ended() ? "interrupted" : baldur_mic_hw_check() ? "NOT in order" : "still in order");
    }
    lower();
    if (!ok) BA_LOG("mic: no microphones: %s", m->why);
    return ok && !m->stopAfter && !ended();
}
bool listen()                                                           // baldur-mic-test
{
    if (!start()) return false;
    uint64_t next = now() + 1000;
    for (uint32_t second = 0; second < m->test && !ended();) {
        if (!step()) {
            fail();
            return false;
        }
        if (now() >= next) {
            levels("test");
            next += 1000;
            ++second;
        }
        nap(5);
    }
    halt("ended (test)");
    return true;
}

void live()
{
    while (!__atomic_load_n(&m->serving, __ATOMIC_ACQUIRE) && !gone()) nap(60000);
    if (gone()) return;
    if (!m->clocks) {
        BA_LOG("mic: the DSP does not hold the clocks of its codec block: no microphones");
        return;
    }
    baldur_mic_hw_wiring(m->wiring);
    if (!probe()) return;
    if (m->test && !listen()) BA_LOG("mic: the test failed; the input device comes all the same");
    m->failed = ~m->generation;
    __atomic_or_fetch(&m->page->state, ShengAudioInputReady, __ATOMIC_ACQ_REL);
    BA_LOG("mic: ready; off until a program records");
    bool noted = false;
    while (!gone()) {
        const uint32_t generation = __atomic_load_n(&m->generation, __ATOMIC_ACQUIRE);
        if (m->quiet) {
            if (m->running) halt("ended");
            nap(60000);
            continue;
        }
        if (const uint32_t rest = __atomic_load_n(&m->rest, __ATOMIC_ACQUIRE); rest & 1) {      // macOS sleeps and the clocks go: from the answer on nothing here is touched
            if (m->running) halt("ended");
            if (__atomic_exchange_n(&m->rested, rest, __ATOMIC_ACQ_REL) != rest) m->wakeLink();
            nap(60000);
            continue;
        }
        if (__atomic_load_n(&m->want, __ATOMIC_ACQUIRE)) {
            m->offAt = 0;
            if (!m->running && m->faults < kMaxFaults && (generation != m->failed || (m->retryAt && now() >= m->retryAt)) && start()) noted = false;
        } else if (m->running && !m->offAt) {
            m->offAt = now() + kKeepMs;                                 // a program that changes its settings stops and starts at once
        } else if (m->running && now() >= m->offAt) {
            halt("ended");
        }
        if (!m->running) {
            nap(m->retryAt && m->want ? 100 : 60000);
            continue;
        }
        if (!step()) {
            fail();
            continue;
        }
        if (!noted && m->runs <= 3 && now() - m->startedAt > 3000) {
            noted = true;
            levels("first seconds");
        }
        nap(5);
    }
    __atomic_and_fetch(&m->page->state, ~static_cast<uint32_t>(ShengAudioInputReady), __ATOMIC_ACQ_REL);
    if (m->up) {
        m->why = "the DSP has gone";
        halt("ABORTED");
    }
}

void run(void *, wait_result_t)
{
    thread_set_thread_name(current_thread(), "baldur-mic");
    live();
    __atomic_store_n(&m->ended, 1u, __ATOMIC_RELEASE);                  // nobody is left who could touch anything
}

IOBufferMemoryDescriptor *shared(uint32_t bytes)
{
    IOBufferMemoryDescriptor *d = IOBufferMemoryDescriptor::inTaskWithOptions(kernel_task,
        static_cast<IOOptionBits>(kIODirectionInOut) | static_cast<IOOptionBits>(kIOMemoryKernelUserShared), round_page(bytes), PAGE_SIZE);
    if (d) memset(d->getBytesNoCopy(), 0, d->getCapacity());
    return d;
}

}  // namespace

// ---- what BaldurAudio.cpp calls -------------------------------------------------------------------------------------------------------

void baldur_mic_start(uint32_t audioLevel, void (*wakeLink)(void))
{
    uint32_t level = 0;
    if (m || !PE_parse_boot_argn("baldur-mic", &level, sizeof level) || !level) return;
    if (level > 2 || (level == 2 && audioLevel < 2)) {
        BA_LOG("mic: baldur-mic=%u with baldur-audio=%u: off", level, audioLevel);
        return;
    }
    Mic *s = static_cast<Mic *>(IOMallocZero(sizeof(Mic)));
    if (!s) return;
    s->lock = IOLockAlloc();
    if (!s->lock) return;
    s->level = level;
    s->wakeLink = wakeLink;
    (void)PE_parse_boot_argn("baldur-mic-stop", &s->stopAfter, sizeof s->stopAfter);
    (void)PE_parse_boot_argn("baldur-mic-test", &s->test, sizeof s->test);
    (void)PE_parse_boot_argn("baldur-mic-bus", &s->wiring, sizeof s->wiring);
    if (s->stopAfter > BaMicDecimate) s->stopAfter = BaMicDecimate;
    if (s->test > 30) s->test = 30;
    m = s;
    BA_LOG("mic: level %u, stop %u, test %u s, bus setting %u", level, s->stopAfter, s->test, s->wiring);
}

void baldur_mic_look(void)
{
    if (m && m->level == 1) baldur_mic_hw_look();
}

void baldur_mic_prepare(ShengAudioControl *page, uint64_t anchor, uint64_t hz)
{
    if (!m || m->level != 2) return;
    uint32_t control = 0, io = 0;
    (void)baldur_audio_pin_read(BA_PIN_CODEC_RESET, &control, &io);     // here, where no second thread looks for a pin
    m->page = page;
    m->anchor = anchor;
    m->hz = hz;
    m->ring = shared(kRingFrames * 4);
    if (!m->ring) {
        BA_LOG("mic: no memory");
        return;
    }
    m->frame = static_cast<uint32_t *>(m->ring->getBytesNoCopy());
    page->in_lead_frames = kLead;
    page->in_channels = 2;
    thread_t t = nullptr;
    if (kernel_thread_start(run, nullptr, &t) == KERN_SUCCESS) thread_deallocate(t);
    else BA_LOG("mic: no thread");
}

void baldur_mic_serving(bool on, bool clocks)
{
    if (!m || !m->ring) return;
    if (on) {
        m->clocks = clocks;
        __atomic_store_n(&m->serving, 1u, __ATOMIC_RELEASE);
    } else {
        __atomic_store_n(&m->dead, 1u, __ATOMIC_RELEASE);
    }
    wake();
}

bool baldur_mic_rest(bool on)
{
    if (!m || !m->ring) return true;
    const uint32_t rest = m->rest;                                      // only the link's owner writes it
    if (bool(rest & 1) != on) {
        __atomic_store_n(&m->rest, rest + 1, __ATOMIC_RELEASE);
        wake();
    }
    return !on || resting();
}

void baldur_mic_link(QcomGlink *link, QcomGlinkChannel *channel, uint32_t slave)
{
    if (!m || !m->ring) return;
    if ((slave & 1u) && !m->dead) {                                     // crashed: from now on no LPASS register is touched
        __atomic_store_n(&m->dead, 1u, __ATOMIC_RELEASE);
        wake();
    }
    for (uint32_t out = m->postOut; out != __atomic_load_n(&m->postIn, __ATOMIC_ACQUIRE);) {
        const Packet *p = &m->post[out % kPosts];
        const int rc = m->dead ? static_cast<int>(QcomGlinkNotOpen) : qcom_glink_send(link, channel, p->data, p->length);
        if (rc == QcomGlinkAgain) return;                               // the next look at the link
        if (rc != QcomGlinkOk) ++m->unsent;
        __atomic_store_n(&m->postOut, ++out, __ATOMIC_RELEASE);
    }
}

bool baldur_mic_answer(const WarAnswer *r)
{
    // The speakers' thread asks the resource manager only before and after it serves and while we rest; in between its answers are ours.
    if (!m || !m->ring || (r->dst_port != kPort && !(r->dst_port == WAR_PRM_IID && m->serving && !resting()))) return false;
    const uint32_t in = m->answerIn;
    if (in - __atomic_load_n(&m->answerOut, __ATOMIC_ACQUIRE) < kAnswers) {
        m->answer[in % kAnswers] = *r;
        __atomic_store_n(&m->answerIn, in + 1, __ATOMIC_RELEASE);
    }
    wake();
    return true;
}

uint32_t baldur_mic_pace(uint32_t ms)
{
    if (!m || !m->ring || m->dead) return ms;
    const uint32_t most = m->busy || m->postOut != m->postIn ? 1 : m->up ? 4 : 250;
    return ms < most ? ms : most;
}

void baldur_mic_quiet(void)
{
    if (!m || !m->ring) return;
    m->quiet = 1;
    wake();
    for (unsigned i = 0; i < 60 && m->up; ++i) IOSleep(5);
}
void baldur_mic_quiesce(void)
{
    if (!m || !m->ring) return;
    m->quiet = 1;
    baldur_mic_hw_reset_low();
}

void baldur_mic_want(bool on)
{
    if (!m || !m->ring) return;
    if (on) __atomic_fetch_add(&m->generation, 1u, __ATOMIC_ACQ_REL);
    __atomic_store_n(&m->want, on ? 1u : 0u, __ATOMIC_RELEASE);
    wake();
}
IOBufferMemoryDescriptor *baldur_mic_ring(void) {return m ? m->ring : nullptr;}

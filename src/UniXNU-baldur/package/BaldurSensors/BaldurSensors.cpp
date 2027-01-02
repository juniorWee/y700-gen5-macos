// SPDX-License-Identifier: BSD-2-Clause-Patent
// The accelerometer of the TB323FU, so that the landscape picture is the right way up however the tablet is held.
//   baldur-sensors=0            nothing (default)
//   baldur-sensors=1            look only: the DSP's state, the sensor files built in, the SMMU, the services the DSP offers. The only thing
//                               sent is the IPC router's greeting; nothing is asked of a sensor.
//   baldur-sensors=2            also gives the DSP's sensor domain its files, streams the accelerometer and turns the picture
//   baldur-sensors-flip=1       90 and 270 swapped (with baldur-portrait=1: 2 swaps top and bottom, 3 both)
//   baldur-sensors-hz=N         samples a second, 5 to 50 (default 10)
//   baldur-sensors-session=N    the DSP's FastRPC session, 3 to 5 (default 3)
//   baldur-light=1 to 3         also streams the light sensor; what for: BaldurLight.cpp. Needs baldur-sensors=2
//   baldur-cover=1              also asks where the magnet of a cover is, while the panel is dark too: BaldurPlatform/BaldurScreen.cpp. Needs the same
//                               (live: debug.baldur_cover)
// The DSP is BaldurAudio's: it starts it and is alone on its link (baldur-audio=2 or 3). Without it there is no sensor. Its thread calls
// baldur_sensors_link/service/pace (BaldurSensors.h), which only copy messages; the work is done in two threads here:
//   files   the DSP's sensor domain reads its configuration and this tablet's calibration through us (SensorsRpc.c), read only. Until it
//           has them it knows no sensor. Once attached it has to be served: left alone, its watchdog takes the whole DSP down after a minute.
//   sensor  the IPC router (QcomQrtr.c), the sensor hub's client (BaldurSensorsHub.h) and the turn (BaldurSensorsTurn.h)
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODeviceMemory.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IORegistryEntry.h>
#include <kern/clock.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>
#include <stdarg.h>

#include "BaldurAudio/BaldurAudioBoard.h"
#include "BaldurLight.h"
#include "BaldurSensors.h"
#include "BaldurSensorsFlow.h"
#include "BaldurSensorsHub.h"
#include "BaldurSensorsSmmu.h"
#include "BaldurSensorsTurn.h"
#include "QcomQrtr.h"
#include "QcomSmem.h"
#include "QcomSmp2p.h"
#include "SensorsRpc.h"

extern "C" {
extern const uint8_t baldur_sensors_pack[];         // made by the build script out of the tablet's own files
extern const uint32_t baldur_sensors_pack_len;      // 0: built without them
bool baldur_screen_lit(void);
bool baldur_screen_cover_wanted(void);
void baldur_screen_cover(bool near);
void baldur_panel_turn_request(uint32_t turn, bool fromSensor);
bool baldur_panel_portrait(void);                       // PanelHold.cpp: four directions, which it shares out between this driver and macOS
void baldur_panel_held(uint32_t held);
void boot_log_flush_now(void) __attribute__((weak_import));
}

namespace {

using namespace baldur_sensors;

constexpr uint32_t kFatal = 1;                                      // bit of the DSP's "slave-kernel" word
constexpr uint32_t kRouterBytes = 2048, kFileBytes = 512, kIntents = 20;
constexpr uint32_t kOurNode = 1, kOurPort = 0x4e01, kLightPort = 0x4e02, kCoverPort = 0x4e03;     // a client of the hub each
constexpr uint32_t kProcess = 1;                                    // Linux's first FastRPC client
constexpr uint32_t kSession = 3;                                    // compute-cb@1, reg 3: streams 0x1003/0x80 and 0x1043/0x20
constexpr uint32_t kPublishMs = 3000;

void slog(const char *format, ...) __attribute__((format(printf, 1, 2)));
void slog(const char *format, ...)
{
    char line[320];
    va_list list;
    va_start(list, format);
    vsnprintf(line, sizeof line, format, list);
    va_end(list);
    IOLog("BALDUR Sensors: %s\n", line);
}
// Before anything that could stop the machine: the log is on flash with this as its last line.
void next(const char *what)
{
    slog("next: %s", what);
    if (&boot_log_flush_now) boot_log_flush_now();
}

uint64_t now()                                                      // milliseconds
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns / 1000000;
}
inline void barrier() {__asm__ volatile("dsb sy" ::: "memory");}

volatile uint32_t *map(uint64_t pa, uint32_t bytes)                 // for the life of the system
{
    IODeviceMemory *memory = IODeviceMemory::withRange(pa, bytes);
    IOMemoryMap *at = memory ? memory->map(kIOMapAnywhere | kIOMapInhibitCache) : nullptr;
    if (memory) memory->release();
    return at ? reinterpret_cast<volatile uint32_t *>(at->getVirtualAddress()) : nullptr;
}

struct Smmu {
    volatile uint32_t *regs;
    uint32_t get(uint32_t at) const {return regs[at / 4];}
    void put(uint32_t at, uint32_t value) const {regs[at / 4] = value; barrier();}
    void pause(uint32_t us) const {IODelay(us);}
};

template <uint32_t Slots, uint32_t Bytes> struct Ring {
    struct {uint32_t length; uint8_t data[Bytes];} slot[Slots];
    uint32_t head, count, lost;

    bool push(const uint8_t *data, uint32_t length)
    {
        if (count == Slots || length > Bytes) {++lost; return false;}
        auto &s = slot[(head + count++) % Slots];
        s.length = length;
        memcpy(s.data, data, length);
        return true;
    }
    void pop() {head = (head + 1) % Slots; --count;}
    void clear() {head = count = 0;}
};

struct Event {bool set;};
struct Flag {                                                       // set by one thread, read by others
    bool value;
    operator bool() const {return __atomic_load_n(&value, __ATOMIC_ACQUIRE);}
    void operator=(bool v) {__atomic_store_n(&value, v, __ATOMIC_RELEASE);}
};

struct Sensors {
    uint32_t level, hz, session, light;                             // boot arguments
    bool pack;

    // The link, all under gLock.
    QcomGlinkChannel *router, *files;
    void (*wake)(void);
    bool linked, routerUp, filesUp, filesReady;
    volatile uint32_t state;                                        // the DSP's
    Flag dead;
    uint64_t busyUntil;
    Ring<4, SSR_MESSAGE> filesOut;
    Ring<12, 1200> routerOut;
    Ring<24, kRouterBytes> routerIn;
    Event filesEvent, sensorEvent;
    struct {uint32_t rounds, in, out, dropped, theirs, free, broken;} seen;     // the link as its owner saw it last

    // The files.
    SsrCore core;
    IOBufferMemoryDescriptor *arena, *table;
    Flag serving;

    // The sensor.
    QcomQrtr qrtr;
    Flow flow, lightFlow, coverFlow;                                // the DSP counts for each of our ports
    uint32_t reports, failures, milestone;
    Hub hub, lightHub, coverHub;
    Turn turn;
    uint32_t node, port, announced;
    Flag streaming;
    uint32_t rest, quiet;                                           // baldur_sensors_rest: odd, a sleep is wished; the wish for which the DSP waits for nothing
    uint32_t turned, turns, faults;
    Hub::Sample last, lastLight, lastCover;
    uint64_t firstAt, publishedAt;
    char text[360];
} *g;

IOLock *gLock;
uint32_t gStarted;                                                  // 0 no, 1 under way, 2 done

void signal(Event &e)                                               // gLock is held
{
    e.set = true;
    IOLockWakeup(gLock, &e, true);
}
void sleep(Event &e, uint32_t ms)
{
    AbsoluteTime until;
    clock_interval_to_deadline(ms, kMillisecondScale, &until);
    IOLockLock(gLock);
    if (!e.set) (void)IOLockSleepDeadline(gLock, &e, until, THREAD_UNINT);
    e.set = false;
    IOLockUnlock(gLock);
}

template <uint32_t Slots, uint32_t Bytes> bool queue(Ring<Slots, Bytes> &to, const bool &up, const uint8_t *data, uint32_t length, uint32_t busy)
{
    IOLockLock(gLock);
    const bool taken = up && !g->dead && to.push(data, length);
    if (taken && g->busyUntil < now() + busy) g->busyUntil = now() + busy;
    void (*wake)(void) = g->wake;
    IOLockUnlock(gLock);
    if (taken && wake) wake();                                      // outside of our lock: it takes the owner's
    return taken;
}

// ---- the DSP's owner calls these -----------------------------------------------------------------------------------------------------

void filesState(void *, QcomGlinkChannel *, int up)
{
    IOLockLock(gLock);
    g->filesUp = up != 0;
    if (!up) g->filesOut.clear();
    if (g->filesReady) ssr_core_channel(&g->core, up);
    signal(g->filesEvent);
    IOLockUnlock(gLock);
}
void filesReceive(void *, QcomGlinkChannel *, const uint8_t *data, uint32_t length)
{
    IOLockLock(gLock);
    if (g->filesReady) ssr_core_receive(&g->core, data, length);
    if (g->busyUntil < now() + 1000) g->busyUntil = now() + 1000;   // a file is read in many small calls
    signal(g->filesEvent);
    IOLockUnlock(gLock);
}
void routerState(void *, QcomGlinkChannel *, int up)
{
    IOLockLock(gLock);
    g->routerUp = up != 0;
    if (!up) g->routerOut.clear();
    signal(g->sensorEvent);
    IOLockUnlock(gLock);
}
void routerReceive(void *, QcomGlinkChannel *, const uint8_t *data, uint32_t length)
{
    IOLockLock(gLock);
    (void)g->routerIn.push(data, length);
    signal(g->sensorEvent);
    IOLockUnlock(gLock);
}

template <uint32_t Slots, uint32_t Bytes> void flush(QcomGlink *link, QcomGlinkChannel *c, Ring<Slots, Bytes> &from)
{
    while (from.count) {
        const auto &s = from.slot[from.head];
        const int rc = qcom_glink_send(link, c, s.data, s.length);
        if (rc == QcomGlinkAgain) return;                           // no buffer of the DSP free yet
        if (rc) ++from.lost;
        from.pop();
    }
}

QcomGlink *gLink;

}  // namespace

extern "C" void baldur_sensors_link(QcomGlink *link, void (*wake)(void))
{
    baldur_sensors_start();
    if (__atomic_load_n(&gStarted, __ATOMIC_ACQUIRE) != 2 || !g || gLink || !link) return;
    static const QcomGlinkClient router = {routerState, routerReceive}, files = {filesState, filesReceive};
    const bool serve = g->level >= 2 && g->pack;
    uint8_t *a = static_cast<uint8_t *>(IOMallocZeroData(kRouterBytes * kIntents)), *b = nullptr;
    if (serve) b = static_cast<uint8_t *>(IOMallocZeroData(kFileBytes * kIntents));
    if (!a || (serve && !b)) {
        slog("no memory for the link's buffers: off");
        return;
    }
    g->router = qcom_glink_channel(link, "IPCRTR", kRouterBytes, kIntents, a, &router, nullptr, 0);
    if (serve) g->files = qcom_glink_channel(link, SSR_CHANNEL, kFileBytes, kIntents, b, &files, nullptr, 0);
    if (!g->router || (serve && !g->files)) slog("the link has no room for another channel");
    IOLockLock(gLock);
    g->wake = wake;
    g->linked = true;
    signal(g->sensorEvent);
    signal(g->filesEvent);
    IOLockUnlock(gLock);
    __atomic_store_n(&gLink, link, __ATOMIC_RELEASE);
}

extern "C" void baldur_sensors_service(uint32_t state)
{
    QcomGlink *link = __atomic_load_n(&gLink, __ATOMIC_ACQUIRE);
    if (!link) return;
    IOLockLock(gLock);
    if (state != g->state) {
        g->state = state;
        if (state & kFatal) {
            g->dead = true;
            if (g->filesReady) ssr_core_channel(&g->core, 0);       // ends a call that waits for it
        }
        signal(g->sensorEvent);
        signal(g->filesEvent);
    }
    if (!g->dead) {
        if (g->files) flush(link, g->files, g->filesOut);
        if (g->router) flush(link, g->router, g->routerOut);
        g->seen = {g->seen.rounds + 1, link->rx_messages, link->tx_messages, link->dropped, 0, 0, link->broken};
        for (unsigned i = 0; g->router && i < QCOM_GLINK_MAX_REMOTE_INTENTS; ++i) {
            g->seen.theirs += g->router->remote[i].valid != 0;
            g->seen.free += g->router->remote[i].valid && !g->router->remote[i].busy;
        }
    }
    IOLockUnlock(gLock);
}

// No message of either side is under way, and no file is being read.
static bool linkIdle()
{
    IOLockLock(gLock);
    const bool idle = !g->filesOut.count && !g->routerOut.count && !g->routerIn.count && now() >= g->busyUntil;
    IOLockUnlock(gLock);
    return idle;
}

extern "C" bool baldur_sensors_dead(void) {return __atomic_load_n(&gStarted, __ATOMIC_ACQUIRE) == 2 && g && g->dead;}

extern "C" bool baldur_sensors_rest(bool rest, uint32_t ms)
{
    if (__atomic_load_n(&gStarted, __ATOMIC_ACQUIRE) != 2 || !g || g->level < 2 || g->dead) return true;    // no sensor domain that waits for us
    IOLockLock(gLock);
    if ((g->rest & 1) != rest) __atomic_store_n(&g->rest, g->rest + 1, __ATOMIC_RELEASE);
    const uint32_t wish = g->rest;
    signal(g->sensorEvent);
    IOLockUnlock(gLock);
    if (!rest) return true;
    for (uint32_t waited = 0; __atomic_load_n(&g->quiet, __ATOMIC_ACQUIRE) != wish && !g->dead; waited += 10) {
        if (!g->serving || waited >= ms) return false;
        IOSleep(10);
    }
    return true;
}

extern "C" uint32_t baldur_sensors_pace(uint32_t ms)
{
    if (!__atomic_load_n(&gLink, __ATOMIC_ACQUIRE) || g->dead) return ms;
    IOLockLock(gLock);
    const bool busy = g->filesOut.count || g->routerOut.count || now() < g->busyUntil;
    IOLockUnlock(gLock);
    const uint32_t most = busy ? 1 : g->streaming ? 40 : 250;
    return ms < most ? ms : most;
}

namespace {

// ---- the files -----------------------------------------------------------------------------------------------------------------------

uint64_t arenaPage(uint32_t i)
{
    IOByteCount left = 0;
    const uint64_t pa = g->arena->getPhysicalSegment(static_cast<IOByteCount>(i) * 4096, &left, kIOMemoryMapperNone);
    return left >= 4096 && !(pa & 0xfff) ? pa : 0;
}
void clean(const void *from, uint32_t bytes)                        // the DSP is coherent by its device tree; this costs nothing
{
    for (uint32_t i = 0; i < bytes; i += 64) __asm__ volatile("dc civac, %0" : : "r"(static_cast<const uint8_t *>(from) + i) : "memory");
    barrier();
}

uint64_t coreNow(void *) {return now();}
int coreSend(void *, const uint8_t *m, uint32_t length) {return queue(g->filesOut, g->filesUp, m, length, 1000) ? 0 : -1;}
void coreWait(void *, uint32_t ms) {sleep(g->filesEvent, ms);}
void coreTrace(void *, const char *line) {slog("%s", strncmp(line, "[sensors] ", 10) ? line : line + 10);}
void corePublish(void *) {clean(g->arena->getBytesNoCopy(), 4096);}
int corePackSize(void *, uint64_t *size) {*size = baldur_sensors_pack_len; return SsrPackOk;}
int corePackRead(void *, uint64_t at, void *to, uint32_t length)
{
    if (at > baldur_sensors_pack_len || length > baldur_sensors_pack_len - at) return -1;
    memcpy(to, baldur_sensors_pack + at, length);
    return 0;
}
void *coreAlloc(void *, uint32_t bytes) {return IOMallocData(bytes);}
int coreTellable(void *) {return !g->dead && g->filesUp;}

void streams(uint32_t group[2][2])
{
    group[0][0] = 0x1000 + g->session;
    group[0][1] = 0x80;
    group[1][0] = 0x1040 + g->session;
    group[1][1] = 0x20;
}
constinit Smmu gSmmu = {};
constinit Context<Smmu, void (*)(const char *, ...)> gContext(gSmmu, slog);

int corePrepare(void *)
{
    uint32_t group[2][2];
    streams(group);
    next("SMMU, one context for the DSP's file calls");
    if (!gSmmu.regs && !(gSmmu.regs = map(kSmmuPa, kSmmuBytes))) return -12;
    const int rc = gContext.on(group, g->table->getPhysicalSegment(0, nullptr, kIOMemoryMapperNone));
    if (!rc) next("the sensor domain of the DSP");
    return rc;
}
const SsrOps kCore = {nullptr, coreNow, coreSend, coreWait, coreTrace, corePublish, corePrepare, corePackSize, corePackRead, coreAlloc, nullptr,
                      coreTellable};

bool memory(SsrConfig *config)
{
    const IOOptionBits both = static_cast<IOOptionBits>(kIODirectionInOut);
    g->arena = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, both, SSR_ARENA_BYTES, 0xfffffff000ull);
    g->table = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, both | static_cast<IOOptionBits>(kIOMemoryPhysicallyContiguous), 0x8000,
                                                                0xffffffc000ull);
    config->bounce = static_cast<uint8_t *>(IOMallocData(SSR_BOUNCE));
    config->shadow = static_cast<uint8_t *>(IOMallocData(SSR_SHADOW_BYTES));
    if (!g->arena || !g->table || !config->bounce || !config->shadow || g->arena->prepare() || g->table->prepare()) return false;
    config->arena = static_cast<uint8_t *>(g->arena->getBytesNoCopy());
    uint64_t *table = static_cast<uint64_t *>(g->table->getBytesNoCopy());
    IOByteCount whole = 0;
    const uint64_t at = g->table->getPhysicalSegment(0, &whole, kIOMemoryMapperNone);
    if (!config->arena || !table || !at || (at & 0xfff) || whole < kTableBytes) return false;
    for (uint32_t i = 0; i < SSR_ARENA_BYTES / 4096; ++i) if (!arenaPage(i)) return false;
    memset(config->arena, 0, SSR_ARENA_BYTES);
    windowTable(table, at, SSR_ARENA_BYTES / 4096, arenaPage);
    clean(config->arena, SSR_ARENA_BYTES);
    clean(table, kTableBytes);
    config->arena_pa = kWindow;
    config->arena_size = SSR_ARENA_BYTES;
    config->process = kProcess;
    config->bank = g->session;
    config->log = 1;
    return true;
}

void filesThread(void *, wait_result_t)
{
    thread_set_thread_name(current_thread(), "baldur-sensors-files");
    while (!g->filesUp && !g->dead) sleep(g->filesEvent, 60000);
    SsrConfig config = {};
    if (g->dead || !memory(&config)) {
        slog("files: %s: no sensors in this boot", g->dead ? "the DSP crashed" : "no memory");
        (void)thread_terminate(current_thread());
    }
    ssr_core_init(&g->core, &kCore, &config);
    IOLockLock(gLock);
    ssr_core_channel(&g->core, g->filesUp);
    g->filesReady = true;
    IOLockUnlock(gLock);
    for (unsigned attempt = 1;; ++attempt) {
        while (!g->dead && ssr_core_step(&g->core)) g->serving = g->core.status.stage >= SsrStListen;
        g->serving = false;
        if (g->dead || attempt == 3 || !ssr_core_retry(&g->core)) break;
        sleep(g->filesEvent, 5000);
        IOSleep(5000);
    }
    slog("files: ended%s: stage %d, error %d, %u calls, %u files opened, %u missing", g->dead ? ", the DSP crashed" : "", g->core.status.stage,
         g->core.status.error, g->core.status.calls, g->core.status.opens, g->core.status.missing);
    (void)thread_terminate(current_thread());
}

// ---- the sensor ----------------------------------------------------------------------------------------------------------------------

bool routerQueue(const uint8_t *packet, uint32_t length) {return queue(g->routerOut, g->routerUp, packet, length, 100);}
int routerSend(void *, const uint8_t *packet, uint32_t length) {return routerQueue(packet, length) ? 0 : -1;}
// Everything that tells where a message got stuck, in two lines.
void report(const char *why)
{
    IOLockLock(gLock);
    const auto seen = g->seen;
    const uint32_t inLost = g->routerIn.lost, outLost = g->routerOut.lost, waiting = g->routerOut.count;
    IOLockUnlock(gLock);
    slog("%s: hub: %u samples, %u requests, %u answers (last %u), %u events (last %u); confirmations: %u asked, %u sent, %u refused%s", why,
         g->hub.samples, g->hub.requests, g->hub.answers, g->hub.lastAnswer, g->hub.events, g->hub.lastEvent, g->flow.asked, g->flow.sent,
         g->flow.refused, g->flow.owed() ? ", one due" : "");
    slog("%s: router: %u in (%u data, %u bad), %u out, lost %u in %u out, %u waiting; link: round %u, %u in, %u out, %u dropped, the DSP's buffers %u, "
         "free %u%s", why, g->qrtr.rx_packets, g->qrtr.rx_data, g->qrtr.rx_bad, g->qrtr.tx_packets + g->flow.sent, inLost, outLost, waiting, seen.rounds,
         seen.in, seen.out, seen.dropped, seen.theirs, seen.free, seen.broken ? ", BROKEN" : "");
}
void routerData(void *, QcomQrtr *, uint32_t port, uint32_t, uint32_t, const uint8_t *data, uint32_t length)
{
    if (port == kOurPort) g->hub.receive(data, length, now());
    if (port == kLightPort) g->lightHub.receive(data, length, now());
    if (port == kCoverPort) g->coverHub.receive(data, length, now());
}
void routerService(void *, QcomQrtr *, uint32_t service, uint32_t instance, uint32_t node, uint32_t port, int added)
{
    if (g->announced++ < 40) slog("the DSP %s service %u.%u at %u:%u%s", added ? "offers" : "withdraws", service, instance & 0xff, node, port,
                                  service == SSC_QMI_SERVICE ? ", the sensor hub" : "");
    if (service != SSC_QMI_SERVICE) return;
    if (!added && (node != g->node || port != g->port)) return;
    g->node = added ? node : 0;
    g->port = added ? port : 0;
    g->hub.service(added != 0);
    g->lightHub.service(added != 0);
    g->coverHub.service(added != 0);
}

bool hubSend(const uint8_t *data, uint32_t length) {return !qcom_qrtr_send_data(&g->qrtr, kOurPort, g->node, g->port, data, length);}
void hubLog(const char *what, int64_t detail) {slog("hub: %s (%lld)", what, static_cast<long long>(detail));}
void hubSample(const Hub::Sample &s, uint64_t ms)
{
    g->last = s;
    if (!g->firstAt) {
        g->firstAt = ms;
        slog("first sample: x %d, y %d, z %d mm/s2", s.x, s.y, s.z);
    }
    static constexpr uint32_t kMilestones[] = {20, 200, 2000, 20000};
    if (g->milestone < 4 && g->hub.samples >= kMilestones[g->milestone]) {
        ++g->milestone;
        report("streaming");
    }
    const uint32_t turn = g->turn.sample(s.x, s.y, s.z, ms);
    if (!turn || turn == g->turned) return;
    g->turned = turn;
    if (++g->turns <= 40) slog("held at x %d, y %d, z %d, taken as the panel's %s edge up: turn %u", s.x, s.y, s.z,
                               turn == 90 ? "left" : turn == 270 ? "right" : turn == 180 ? "bottom" : "top", turn);
    if (g->turn.four) baldur_panel_held(turn % 360);
    else baldur_panel_turn_request(turn, true);
}
const Hub::Ops kHub = {hubSend, hubLog, hubSample};

bool lightSend(const uint8_t *data, uint32_t length) {return !qcom_qrtr_send_data(&g->qrtr, kLightPort, g->node, g->port, data, length);}
void lightLog(const char *what, int64_t detail) {slog("hub, light: %s (%lld)", what, static_cast<long long>(detail));}
void lightSample(const Hub::Sample &s, uint64_t)
{
    g->lastLight = s;
    baldur_light_sample(s.x);
}
const Hub::Ops kLight = {lightSend, lightLog, lightSample};

bool coverSend(const uint8_t *data, uint32_t length) {return !qcom_qrtr_send_data(&g->qrtr, kCoverPort, g->node, g->port, data, length);}
void coverLog(const char *what, int64_t detail) {slog("hub, magnet: %s (%lld)", what, static_cast<long long>(detail));}
void coverSample(const Hub::Sample &s, uint64_t)
{
    g->lastCover = s;
    if (g->coverHub.samples <= 40) slog("magnet: %s, status %d", s.x ? "near" : "far", s.y);
    if (s.y) baldur_screen_cover(s.x != 0);                          // 0: the sensor does not trust itself yet
}
const Hub::Ops kCover = {coverSend, coverLog, coverSample};

const char *stateName()
{
    static const char *const kNames[] = {"waiting for the sensor hub", "looking for the accelerometer", "accelerometer idle", "streaming", "given up"};
    return g->dead ? "the DSP crashed" : !g->linked ? "waiting for the DSP" : g->level < 2 ? "looking only" : !g->pack ? "no sensor files"
                   : !g->serving ? "bringing the files" : kNames[g->hub.state()];
}
// ioreg -p IODeviceTree -n chosen: "baldur-sensors"
void publish(uint64_t ms)
{
    char text[sizeof g->text];
    if (g->publishedAt && ms - g->publishedAt < kPublishMs) return;
    const auto tenths = [](int32_t v) {return (v + (v < 0 ? -50 : 50)) / 100;};
    const int32_t x = tenths(g->last.x), y = tenths(g->last.y), z = tenths(g->last.z);
    snprintf(text, sizeof text, "%s; x %d y %d z %d (0.1 m/s2); turn %u, %u turns, %u samples; files %u opened %u missing; "
             "requests %u, answers %u, confirmed %u of %u", stateName(), x, y, z, g->turned, g->turns, g->hub.samples, g->core.status.opens,
             g->core.status.missing, g->hub.requests, g->hub.answers, g->flow.sent, g->flow.asked);
    if (g->light) {
        const size_t used = strlen(text);
        snprintf(text + used, sizeof text - used, "; light %d lux, %u values", g->lastLight.x / 1000, g->lightHub.samples);
    }
    if (g->coverHub.requests) {
        const size_t used = strlen(text);
        snprintf(text + used, sizeof text - used, "; magnet %s, status %d, %u values", !g->coverHub.samples ? "unknown" : g->lastCover.x ? "near" : "far",
                 g->lastCover.y, g->coverHub.samples);
    }
    if (!strncmp(text, g->text, sizeof text)) return;
    g->publishedAt = ms;
    strlcpy(g->text, text, sizeof g->text);
    IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane);
    if (!chosen) return;
    (void)chosen->setProperty("baldur-sensors", text);
    chosen->release();
}

// The DSP's state out of shared memory, read only.
void lookAtDsp()
{
    QcomSmem memory = {reinterpret_cast<volatile uint8_t *>(map(BA_SMEM_PA, BA_SMEM_BYTES)), static_cast<uint32_t>(BA_SMEM_BYTES)};
    QcomSmemPartition partition;
    uint32_t at = 0, size = 0;
    if (!memory.base || qcom_smem_partition(&memory, QCOM_SMEM_HOST_APPS, BA_ADSP_PID, &partition)) {
        slog("DSP: no partition for it in shared memory");
        return;
    }
    if (qcom_smem_find(&memory, &partition, BA_SMP2P_IN, &at, &size)) {
        slog("DSP: off, it has never started in this boot");
        return;
    }
    QcomSmp2p view = {};
    view.in = reinterpret_cast<volatile uint32_t *>(memory.base + at);
    view.remote_pid = BA_ADSP_PID;
    const int entry = qcom_smp2p_check_in(view.in, 0, BA_ADSP_PID) ? -1 : qcom_smp2p_find_in(&view, "slave-kernel");
    slog("DSP: state %d (1 crashed, 2 ready, -1 no word yet)", entry < 0 ? -1 : static_cast<int>(qcom_smp2p_in_value(&view, entry)));
}

bool checkPack()
{
    SspHeader h;
    SspPack p = {};
    if (!baldur_sensors_pack_len) {
        slog("files: this kernel was built without the tablet's sensor files (local/sensors-fw)");
        return false;
    }
    if (ssp_header(baldur_sensors_pack, baldur_sensors_pack_len, &h) || h.total != baldur_sensors_pack_len ||
        ssp_table_bytes(&h) > baldur_sensors_pack_len - SSP_HEADER || ssp_open(&p, &h, baldur_sensors_pack + SSP_HEADER)) {
        slog("files: the pack is damaged");
        return false;
    }
    const int registry = ssp_find(&p, "/mnt/vendor/persist/sensors/registry/registry");
    slog("files: %u entries, %u bytes, registry %s", h.count, baldur_sensors_pack_len, registry < 0 ? "MISSING" : "there");
    return registry >= 0;
}

void sensorThread(void *, wait_result_t)
{
    thread_set_thread_name(current_thread(), "baldur-sensors");
    next("shared memory");
    lookAtDsp();
    next("SMMU, reads only");
    gSmmu.regs = map(kSmmuPa, kSmmuBytes);
    uint32_t group[2][2];
    streams(group);
    if (gSmmu.regs) slog("SMMU: the DSP's streams %#x and %#x: %d (0: free for us)", group[0][0], group[1][0], gContext.look(group));
    slog("waiting for the DSP's link (baldur-audio=2 or 3 brings it up)");

    qcom_qrtr_init(&g->qrtr, kOurNode, routerSend, nullptr);
    qcom_qrtr_set_data_hook(&g->qrtr, routerData, nullptr);
    qcom_qrtr_set_service_hook(&g->qrtr, routerService, nullptr);
    g->flow.begin(kOurNode, routerQueue);
    g->lightFlow.begin(kOurNode, routerQueue);
    g->coverFlow.begin(kOurNode, routerQueue);
    g->hub.begin(&kHub, g->hz);
    g->lightHub.begin(&kLight, 5, &kLightSensor);
    g->coverHub.begin(&kCover, 5, &kMagnetSensor);
    bool greeted = false, told = false;
    uint64_t linkedAt = 0;
    uint32_t rest = 500;
    static uint8_t packet[kRouterBytes];
    while (!g->dead) {
        sleep(g->sensorEvent, rest < 250 ? rest : g->hub.waiting() || g->lightHub.waiting() || g->coverHub.waiting() || g->hub.streaming() ? 250 : 500);
        const uint64_t ms = now();
        if (g->linked && !linkedAt) {
            linkedAt = ms;
            slog("on the DSP's link: router%s registered", g->files ? " and files" : "");
        }
        if (linkedAt && !told && !g->routerUp && ms - linkedAt > 60000) {
            told = true;
            slog("the DSP has not opened its router for a minute (state %u)", g->state);
        }
        if (g->routerUp && !greeted) {
            slog("router open: greeting the DSP");
            qcom_qrtr_start(&g->qrtr);
            greeted = g->qrtr.hello_sent;
        } else if (!g->routerUp && greeted) {
            slog("router closed");
            greeted = false;
            g->flow.begin(kOurNode, routerQueue);
            g->lightFlow.begin(kOurNode, routerQueue);
            g->coverFlow.begin(kOurNode, routerQueue);
            qcom_qrtr_init(&g->qrtr, kOurNode, routerSend, nullptr);
            qcom_qrtr_set_data_hook(&g->qrtr, routerData, nullptr);
            qcom_qrtr_set_service_hook(&g->qrtr, routerService, nullptr);
            g->hub.service(false);
            g->lightHub.service(false);
            g->coverHub.service(false);
        }
        for (;;) {
            uint32_t length = 0;
            IOLockLock(gLock);
            if (g->routerIn.count) {
                const auto &s = g->routerIn.slot[g->routerIn.head];
                length = s.length;
                memcpy(packet, s.data, length);
                g->routerIn.pop();
            }
            IOLockUnlock(gLock);
            if (!length) break;
            const uint32_t to = Flow::toPort(packet, length);
            Flow &flow = to == kLightPort ? g->lightFlow : to == kCoverPort ? g->coverFlow : g->flow;
            const bool confirm = flow.take(packet, length);
            (void)qcom_qrtr_receive(&g->qrtr, packet, length);
            if (!confirm) continue;
            flow.answer();
            if (flow.asked <= 3) slog("router: the DSP asks for confirmation %u: %s", flow.asked, flow.owed() ? "the link refuses, again later" : "sent");
        }
        if (g->routerUp) {                                          // one that was refused
            g->flow.answer();
            g->lightFlow.answer();
            g->coverFlow.answer();
        }
        if (g->level >= 2 && g->serving) {
            const uint32_t wish = __atomic_load_n(&g->rest, __ATOMIC_ACQUIRE);
            const bool still = wish & 1, lit = baldur_screen_lit() && !still;
            if (!lit) g->turn.forget();
            g->hub.tick(now(), lit);                                // not ms: samples have come since, and turning the picture takes half a second
            if (g->hub.failures != g->failures && g->reports++ < 8) report("trouble");
            g->failures = g->hub.failures;
            if (g->light) {
                g->lightHub.tick(now(), lit);
                rest = baldur_light_tick(now(), lit && g->lightHub.alive());
            }
            g->coverHub.tick(now(), baldur_screen_cover_wanted() && !still);    // lit or dark
            if (still && g->hub.idle() && g->lightHub.idle() && g->coverHub.idle() && linkIdle()) __atomic_store_n(&g->quiet, wish, __ATOMIC_RELEASE);
            g->streaming = g->hub.streaming() || g->lightHub.streaming();       // not the magnet: it has a quarter of a second in the dark
        }
        uint64_t address = 0;
        uint32_t status = 0;
        if (g->serving && g->faults < 5 && gContext.fault(&address, &status)) {
            ++g->faults;
            slog("SMMU: it refused the DSP an access to %#llx (%08x)", static_cast<unsigned long long>(address), status);
        }
        publish(ms);
    }
    slog("the DSP crashed: no more sensors in this boot, %u samples, %u turns so far", g->hub.samples, g->turns);
    g->publishedAt = 0;
    publish(now());
    (void)thread_terminate(current_thread());
}

}  // namespace

extern "C" void baldur_sensors_start(void)
{
    uint32_t level = 0, value = 0, none = 0;
    if (!PE_parse_boot_argn("baldur-sensors", &level, sizeof level) || !level) return;
    if (!__atomic_compare_exchange_n(&gStarted, &none, 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        for (unsigned i = 0; i < 1000 && __atomic_load_n(&gStarted, __ATOMIC_ACQUIRE) == 1; ++i) IOSleep(1);
        return;
    }
    Sensors *s = static_cast<Sensors *>(IOMallocZero(sizeof(Sensors)));
    gLock = IOLockAlloc();
    if (s && gLock && level <= 2) {
        s->level = level;
        s->hz = PE_parse_boot_argn("baldur-sensors-hz", &value, sizeof value) ? value : 10;
        s->session = PE_parse_boot_argn("baldur-sensors-session", &value, sizeof value) && value >= 3 && value <= 5 ? value : kSession;
        s->turn.four = baldur_panel_portrait();
        if (!PE_parse_boot_argn("baldur-sensors-flip", &value, sizeof value)) value = 0;
        s->turn.flip = s->turn.four ? value & 1 : value != 0;
        s->turn.flipUpright = s->turn.four && (value & 2);
        slog("level %u: %u samples a second, session %u%s", level, s->hz, s->session, s->turn.flip ? ", turned over" : "");
        s->pack = checkPack();
        s->light = baldur_light_level();
        if (s->light && level < 2) slog("baldur-light needs baldur-sensors=2: no light");
        g = s;
        thread_t t = nullptr;
        if (kernel_thread_start(sensorThread, nullptr, &t) == KERN_SUCCESS) thread_deallocate(t);
        t = nullptr;
        if (level >= 2 && s->pack && kernel_thread_start(filesThread, nullptr, &t) == KERN_SUCCESS) thread_deallocate(t);
    } else {
        slog("level %u: off%s", level, level > 2 ? ", there is only 1 and 2" : ", no memory");
    }
    __atomic_store_n(&gStarted, 2, __ATOMIC_RELEASE);
}

// SPDX-License-Identifier: BSD-2-Clause-Patent
// Wi-Fi of the Lenovo Legion Y700 Gen 5 (TB323FU, SM8850P): the WCN7860 "Peach" on PCIe 0, run by the Ath12kWifi core (Linux ath12k,
// mac80211 and cfg80211 on a small shim). This file starts it, gives the core what it asks a board for, and runs its one thread.
//
// Boot argument baldur-wifi: 0 or absent = nothing at all; 1 = look (registers, SMMU, memory attribute, firmware; the chip stays off);
// 2 = Wi-Fi with en0; 3 = chip on, link and SMMU, then stop; 4 = firmware and one scan, without en0. docs/baldur-wifi.md has the rest.
// Structure and the main loop follow iceland package/wifi/IcelandWifiRuntime.cpp; origin and changes are in UPSTREAM.
//
// A failure is logged, the radio is switched off and the thread ends or sleeps for good: nothing here stops macOS on purpose.
#include "BaldurWifiInternal.h"
#include "BaldurWcnPower.h"
#include <IOKit/IOLocks.h>
#include <IOKit/IODeviceTreeSupport.h>
#include <IOKit/IORegistryEntry.h>
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <libkern/c++/OSData.h>
#include <pexpert/pexpert.h>
#include <stdarg.h>
#include <string.h>
#include <sys/errno.h>
#include <sys/kern_control.h>
#include <sys/kpi_mbuf.h>

#include "nw_abi.h"
#include "nw_control_endpoint.h"

extern "C" {
void baldur_wifi_start(void);
void boot_log_flush_now(void) __attribute__((weak_import));     // the log so far, to flash
void _disable_preemption(void);
void _enable_preemption(void);
int get_preemption_level(void);
void thread_yield_to_preemption(void);
void nw_wifi_rx_state(char *text, int size);                    // the core's own receive counters
void nw_wifi_ring_state(char *text, int size);
// The tablet's own firmware, linked in by the build script: bytes, then {size, first digits of the SHA-256}.
#define FIRMWARE(name) extern const uint8_t baldur_wifi_fw_##name[]; extern const uint32_t baldur_wifi_fw_##name##_len[2];
FIRMWARE(amss) FIRMWARE(m3) FIRMWARE(aux) FIRMWARE(bdf) FIRMWARE(regdb) FIRMWARE(qdss)
#undef FIRMWARE
}

// The core's own variables (scripts/build-baldur-wifi.py puts nwk_ before its names).
extern "C" unsigned int nwk_ath12k_debug_mask;
extern "C" void nwk_nw_wifi_htt_stats(int kind);

namespace baldur_wifi {

void step(const char *what)
{
    WLOG("next: %s", what);
    if (&boot_log_flush_now) boot_log_flush_now();
}

namespace {

enum Level : unsigned {Off, Look, Full, LinkOnly, ScanOnly};
unsigned gLevel;
bool gVerbose;                                                  // boot argument log-wifi=1: the core's debug lines and firmware statistics
unsigned gDebugMask;                                            // boot argument baldur-wifi-debug: ath12k's debug categories (debug.h), 0x212: WMI, MAC, rules
volatile uint32_t gDead;                                        // the core must not be entered any more
thread_t gWorker;

bool dead() { return __atomic_load_n(&gDead, __ATOMIC_ACQUIRE) != 0; }

uint64_t nowNs()
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
    return ns;
}
uint64_t bootNs()
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_continuous_time(), &ns);
    return ns;
}
uint64_t nowMs() { return nowNs() / 1000000ull; }

// ---- log ----
uint32_t gRepeated, gDropped;

int hexDigit(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

// Hardware addresses identify people's devices and places: they are not logged, except the two that mean nothing (all ff, all 00).
void hideAddresses(char *text)
{
    for (size_t i = 0; text[i]; ++i) {
        unsigned digits = 0;
        bool same = true;
        while (digits < 12) {
            const size_t at = i + digits / 2 * 3 + (digits & 1);
            if (digits && !(digits & 1) && text[at - 1] != ':') break;
            if (hexDigit(text[at]) < 0) break;
            same = same && (text[at] == text[i]) && (text[i] == '0' || text[i] == 'f');
            ++digits;
        }
        if (digits < 12) continue;
        if (!same)
            for (unsigned d = 0; d < 12; ++d) text[i + d / 2 * 3 + (d & 1)] = 'x';
        i += 16;
    }
}

bool contains(const char *text, const char *word)
{
    const size_t length = strlen(word);
    for (; *text; ++text)
        if (!strncmp(text, word, length)) return true;
    return false;
}

void coreLog(int level, const char *line)
{
    if (!line || !*line || (level > 6 && !gVerbose)) return;
    char text[240];
    strlcpy(text, line, sizeof text);
    hideAddresses(text);
    uint32_t hash = 2166136261u ^ static_cast<uint32_t>(level);
    for (const char *c = text; *c; ++c) hash = (hash ^ static_cast<uint8_t>(*c)) * 16777619u;
    static uint32_t recent[8];
    static unsigned at, second, inSecond, warnings, requests, infos, awdl;
    for (const uint32_t known : recent)
        if (known == hash) {
            ++gRepeated;
            return;
        }
    recent[at++ & 7u] = hash;
    const unsigned now = static_cast<unsigned>(nowMs() / 1000);
    if (now != second) {
        second = now;
        inSecond = 0;
    }
    const bool warning = level <= 4, ours = contains(text, "wifi-net:"), airdrop = contains(text, "awdl:");
    const unsigned scale = gVerbose ? 4 : 1;                    // the whole log holds 512 KiB, for every driver
    unsigned &count = warning ? warnings : ours ? requests : airdrop ? awdl : infos;
    if (inSecond >= (gDebugMask ? 400u : 40u) || count >= (warning ? 500u : ours ? 800u : 400u) * scale) {
        ++gDropped;
        return;
    }
    ++inSecond;
    ++count;
    IOLog("BALDUR Wifi: [%d] %s\n", level, text);
}

// ---- waiting: an interrupt, a frame to send or a request ends it ----
volatile uint32_t gWake;

void waitFor(unsigned ms)
{
    if (__atomic_exchange_n(&gWake, 0u, __ATOMIC_ACQ_REL)) return;
    assert_wait_timeout(event_t(&gWake), THREAD_UNINT, ms, NSEC_PER_MSEC);
    if (__atomic_exchange_n(&gWake, 0u, __ATOMIC_ACQ_REL)) {
        clear_wait(current_thread(), THREAD_AWAKENED);
        return;
    }
    thread_block(THREAD_CONTINUE_NULL);
    __atomic_store_n(&gWake, 0u, __ATOMIC_RELEASE);             // every caller looks for work after this
}

[[noreturn]] void sleepForever()
{
    static uint32_t never;
    for (;;) {
        assert_wait(event_t(&never), THREAD_UNINT);
        thread_block(THREAD_CONTINUE_NULL);
    }
}

// From inside the core, where nothing can be unwound: the network side is told first, so that no other thread enters the core again.
// Only the worker switches the chip off: it alone reads the chip's registers, and they must not go away under it.
[[noreturn]] void park(const char *why)
{
    const bool worker = current_thread() == gWorker;
    __atomic_store_n(&gDead, 1u, __ATOMIC_RELEASE);
    while (get_preemption_level() > 0) _enable_preemption();     // a lock of the core may be held; everything below can block
    WLOG("stopped: %s%s", why, worker ? "" : " (on a thread of macOS)");
    baldur_wifi_net_failed();
    if (worker) pcieStop(why);
    else baldur_wifi_wake();
    if (&boot_log_flush_now) boot_log_flush_now();
    sleepForever();
}

// ---- what the core asks the board for ----
void platformSleep(unsigned ms)
{
    if (ms) waitFor(ms);
}

// Called on every round of the core, also inside its waits. The link is looked at first: the registers behind a dead link must not be read.
void platformPoll()
{
    static uint64_t nextLook, nextRestore;
    const uint64_t now = nowMs();
    if (dead()) park("the core stopped on another thread");
    if (now >= nextLook) {
        nextLook = now + 2;
        if (!pcieAlive()) park("the PCIe link is gone");
    }
    if (now >= nextRestore) {
        nextRestore = now + 100;
        (void)pcieRestoreAfterReset();
    }
    nw_wifi_irq_mode(msiTrusted());
    if (const uint32_t vectors = msiTake()) nw_wifi_irq_pending(vectors);
    nw_wifi_poll();
}

void platformHalt() { park("the core found a state it cannot go on from (see the line before)"); }

void *platformAlloc(size_t bytes)
{
    size_t *memory = static_cast<size_t *>(IOMalloc(bytes + 16));
    if (!memory) return nullptr;
    *memory = bytes + 16;
    return memory + 2;
}
void platformFree(void *memory)
{
    if (!memory) return;
    size_t *start = static_cast<size_t *>(memory) - 2;
    IOFree(start, *start);
}
void platformDelay(unsigned us) { IODelay(us); }

struct Blob {
    const char *name;
    const uint8_t *data;
    const uint32_t *size;
};
const Blob kFirmware[] = {
    {"amss.bin", baldur_wifi_fw_amss, baldur_wifi_fw_amss_len},
    {"m3.bin", baldur_wifi_fw_m3, baldur_wifi_fw_m3_len},
    {"aux_ucode.bin", baldur_wifi_fw_aux, baldur_wifi_fw_aux_len},
    {"board.bin", baldur_wifi_fw_bdf, baldur_wifi_fw_bdf_len},
    {"regdb.bin", baldur_wifi_fw_regdb, baldur_wifi_fw_regdb_len},
    {"qdss.cfg", baldur_wifi_fw_qdss, baldur_wifi_fw_qdss_len},
    {"qdss_trace_config.cfg", baldur_wifi_fw_qdss, baldur_wifi_fw_qdss_len},
};

int platformFirmware(const char *path, const uint8_t **data, size_t *size)
{
    if (!path || !data || !size) return -1;
    const char *name = path;
    for (const char *c = path; *c; ++c)
        if (*c == '/') name = c + 1;
    if (!strcmp(name, "wlan_mac.bin")) {                        // this tablet's chip and firmware report no address of its own
        static char text[32];
        if (!text[0]) {
            uint8_t m[6];
            baldur_wifi_mac(m);
            snprintf(text, sizeof text, "address=%02x%02x%02x%02x%02x%02x\n", m[0], m[1], m[2], m[3], m[4], m[5]);
        }
        *data = reinterpret_cast<const uint8_t *>(text);
        *size = strlen(text);
        return 0;
    }
    for (const Blob &blob : kFirmware) {
        if (strcmp(name, blob.name)) continue;
        *data = blob.data;
        *size = blob.size[0];
        return blob.size[0] ? 0 : -1;
    }
    return -1;                                                  // firmware-2.bin, board-2.bin: the core goes on with the files above
}

int platformMessageTarget(uint32_t *low, uint32_t *high, uint32_t *data)
{
    *low = static_cast<uint32_t>(kDmaBase);                     // the arena's first page
    *high = static_cast<uint32_t>(kDmaBase >> 32);
    *data = 0;
    return 0;
}

const lx_platform kPlatform = {
    nowMs, platformSleep, platformPoll, coreLog, platformHalt, platformAlloc, platformFree, dmaAlloc, dmaFree, dmaBus, dmaSync,
    platformFirmware, nowNs, bootNs, platformDelay, _disable_preemption, _enable_preemption,
};
nw_board gBoard;

// ---- the supplicant's socket: a kernel control only root can open (from iceland/sheng) ----
struct Client {
    uint64_t session;
    uint32_t unit;
};
kern_ctl_ref gControl;
IOLock *gControlLock;
Client *gClient;

errno_t controlError(int status)
{
    switch (status) {
    case NW_CONTROL_OK: return 0;
    case NW_CONTROL_INVALID: return EINVAL;
    case NW_CONTROL_BUSY: return EWOULDBLOCK;
    case NW_CONTROL_NOT_READY: return ENXIO;
    case NW_CONTROL_AUTH_FAILED: return EACCES;
    case NW_CONTROL_TIMED_OUT: return ETIMEDOUT;
    case NW_CONTROL_UNSUPPORTED: return EOPNOTSUPP;
    case NW_CONTROL_NO_MEMORY: return ENOBUFS;
    case NW_CONTROL_NOT_FOUND: return ENOENT;
    case NW_CONTROL_STALE: return ESTALE;
    default: return EIO;
    }
}
errno_t controlConnect(kern_ctl_ref, sockaddr_ctl *address, void **info)
{
    if (dead()) return ENXIO;
    Client *client = static_cast<Client *>(IOMallocZeroData(sizeof(Client)));
    if (!client) return ENOMEM;
    const int status = nw_wifi_control_attach(&client->session);
    if (status) {
        IOFreeData(client, sizeof *client);
        return controlError(status);
    }
    client->unit = address->sc_unit;
    IOLockLock(gControlLock);
    gClient = client;
    IOLockUnlock(gControlLock);
    *info = client;
    return 0;
}
errno_t controlDisconnect(kern_ctl_ref, uint32_t, void *info)
{
    Client *client = static_cast<Client *>(info);
    if (!client) return 0;
    if (!dead()) nw_wifi_control_detach(client->session);
    IOLockLock(gControlLock);
    if (gClient == client) gClient = nullptr;
    IOLockUnlock(gControlLock);
    IOFreeData(client, sizeof *client);
    return 0;
}
int controlRead(void *source, void *destination, size_t length) { return mbuf_copydata(static_cast<mbuf_t>(source), 0, length, destination); }
errno_t controlReceive(kern_ctl_ref, uint32_t, void *info, mbuf_t packet, int)
{
    const int status = dead() || !info ? NW_CONTROL_NOT_READY
                                       : nw_wifi_control_receive(static_cast<Client *>(info)->session, mbuf_pkthdr_len(packet), controlRead, packet);
    mbuf_freem(packet);
    return controlError(status);
}
void controlRoom(kern_ctl_ref, uint32_t, void *info, int)
{
    if (info && !dead()) nw_wifi_control_writable(static_cast<Client *>(info)->session);
}
errno_t controlOption(kern_ctl_ref, uint32_t, void *info, int option, void *data, size_t *length)
{
    if (option != NW_CONTROL_GET_SESSION) return ENOPROTOOPT;
    if (!length || !info) return EINVAL;
    const uint64_t session = static_cast<Client *>(info)->session;
    if (!data || *length < sizeof session) {
        *length = sizeof session;
        return EMSGSIZE;
    }
    memcpy(data, &session, sizeof session);
    *length = sizeof session;
    return 0;
}
int controlSend(void *, uint64_t session, const void *bytes, size_t length)
{
    IOLockLock(gControlLock);
    const bool ours = gClient && gClient->session == session;
    const uint32_t unit = ours ? gClient->unit : 0;
    IOLockUnlock(gControlLock);
    if (!ours) return NW_CONTROL_SEND_CLOSED;
    const errno_t result = ctl_enqueuedata(gControl, unit, const_cast<void *>(bytes), length, CTL_DATA_EOR);
    if (!result) return NW_CONTROL_SEND_OK;
    return result == ENOBUFS || result == EWOULDBLOCK ? NW_CONTROL_SEND_AGAIN : NW_CONTROL_SEND_CLOSED;
}
void controlWake(void *) { baldur_wifi_wake(); }

errno_t controlStart()
{
    if (!(gControlLock = IOLockAlloc())) return ENOMEM;
    static const nw_control_transport transport = {nullptr, controlSend, controlWake};
    if (const int status = nw_wifi_control_transport_set(&transport)) return controlError(status);
    kern_ctl_reg request = {};
    strlcpy(request.ctl_name, NW_CONTROL_NAME, sizeof request.ctl_name);
    request.ctl_flags = CTL_FLAG_PRIVILEGED;
    request.ctl_sendsize = 256 * 1024;
    request.ctl_recvsize = 512 * 1024;
    request.ctl_connect = controlConnect;
    request.ctl_disconnect = controlDisconnect;
    request.ctl_send = controlReceive;
    request.ctl_getopt = controlOption;
    request.ctl_rcvd = controlRoom;
    return ctl_register(&request, &gControl);
}

// ---- the thread ----
uint64_t gBegan, gReadyAt, gSessionAt;
bool gGaveUp, gScanTold;
unsigned gScanTries;

uint64_t since(uint64_t from) { return from ? nowMs() - from : 0; }

void scanFinished() { baldur_wifi_wake(); }

void radioReady()
{
    gReadyAt = nowMs();
    nw_wifi_status status = {};
    nw_wifi_status_get(&status);
    uint8_t own[6];
    baldur_wifi_mac(own);
    WLOG("radio ready %llu ms after the start, %u channels, address %s", since(gBegan), status.channels,
         memcmp(own, status.mac, sizeof own) ? "from the firmware" : "ours");
    if (gLevel == Full) {
        baldur_wifi_net_ready(status.mac);
        return;
    }
    static const nw_wifi_events events = {scanFinished, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
    nw_wifi_set_events(&events);
    nw_wifi_power(1);
}

// The receive side from the inside: frames and errors by ring, free and waiting entries. For when nothing arrives.
void logReceive(const char *why)
{
    char text[240];
    nw_wifi_rx_state(text, sizeof text);
    WLOG("%s: rx %s", why, text);
    nw_wifi_ring_state(text, sizeof text);
    WLOG("%s: rings %s", why, text);
}

// One scan as soon as the supplicant is there (scans go through it); how many networks were heard, by band and nothing else.
void firstScan(uint64_t now, const nw_control_stats &control)
{
    if (gScanTold) return;
    if (nw_wifi_stats.scans) {
        gScanTold = true;
        const int count = nw_wifi_bss_count();
        unsigned low = 0, middle = 0, high = 0;
        for (int i = 0; i < count && i < 512; ++i) {
            nw_bss_info bss = {};
            if (nw_wifi_bss_get(i, &bss)) continue;
            ++(bss.freq_mhz < 3000 ? low : bss.freq_mhz < 5925 ? middle : high);
        }
        WLOG("first scan: %d networks (2.4 GHz %u, 5 GHz %u, 6 GHz %u)", count, low, middle, high);
        if (!count) logReceive("nothing heard");
        return;
    }
    static uint64_t next;
    if (!control.active_session) {
        gSessionAt = 0;
        static bool told;
        if (!told && since(gReadyAt) > 60000) {
            told = true;
            WLOG("no supplicant after 60 s: without unixnu-wpa_supplicant (docs/baldur-wifi.md) there are no scans and no joins");
        }
        return;
    }
    if (!gSessionAt) {
        gSessionAt = now;
        next = now + 1000;
        WLOG("the supplicant is connected");
    }
    if (now < next || gScanTries >= 6) return;
    next = now + 10000;
    ++gScanTries;
    WLOG("first scan asked for: %d", nw_wifi_scan(nullptr, 0));
}

// Joined, but nothing has come in for 20 s although a dozen frames went out: leave the network, macOS joins again.
void watchReceive(uint64_t now, uint32_t state)
{
    static uint32_t frames, sent;
    static uint64_t quietSince, left, asked;
    const uint32_t framesNow = nw_wifi_stats.frames, sentNow = baldur_wifi_net_sent();
    if (state != NW_STA_UP || framesNow != frames || !quietSince) {
        frames = framesNow;
        sent = sentNow;
        quietSince = now;
        return;
    }
    if (gDebugMask && sentNow != sent && now - quietSince >= 5000 && asked != quietSince) {   // what the radio itself counted: sent, heard, errors, rates
        asked = quietSince;
        logReceive("5 s of silence");
        static const int kinds[] = {1, 2, 5, 9, 37};
        for (const int kind : kinds) nwk_nw_wifi_htt_stats(kind);
    }
    if (sentNow - sent < 12 || now - quietSince < 20000 || now - left < 60000) return;
    WLOG("%u frames sent and none received in %llu s: leaving the network", sentNow - sent, (now - quietSince) / 1000);
    logReceive("silence");
    left = quietSince = now;
    sent = sentNow;
    baldur_wifi_net_leave();
}

void report(const nw_wifi_status &status, const nw_control_stats &control)
{
    char memory[96], smmu[64], link[128] = {};
    dmaText(memory, sizeof memory);
    smmuFaults(smmu, sizeof smmu);
    pcieLinkText(link, sizeof link);
    WLOG("%llu s: stage %u, station %u (%d) %u MHz %d dBm, scans %u, networks %d, frames in %u out %u, error %d", since(gBegan) / 1000,
         nw_wifi_stats.stage, status.state, status.result, status.freq_mhz, status.signal_dbm, nw_wifi_stats.scans, nw_wifi_bss_count(),
         nw_wifi_stats.frames, baldur_wifi_net_sent(), nw_wifi_stats.last_err);
    WLOG("%llu s: supplicant %s (%llu requests, last %u/%u), interrupts %u vectors %08x%s, link %s, %s, %s, log lines repeated %u dropped %u",
         since(gBegan) / 1000, control.active_session ? "connected" : "absent", control.dispatched, control.last_operation, control.last_status,
         gMsiInterrupts, gMsiVectors, msiTrusted() ? "" : " (polling)", link, memory, smmu, gRepeated, gDropped);
    if (status.state != NW_STA_UP) return;
    nw_wifi_link_state(link, sizeof link);
    if (link[0]) WLOG("%llu s: %s", since(gBegan) / 1000, link);
}

void housekeeping(uint64_t now)
{
    static uint64_t nextCheck, nextLook, nextReport;
    if (now >= nextCheck) {
        nextCheck = now + 25;
        msiCheck(now);
    }
    if (!gReadyAt && nw_wifi_stats.stage >= 4) radioReady();
    if (now < nextLook) return;
    nextLook = now + 1000;
    if (!gReadyAt && !gGaveUp && since(gBegan) > 90000) {
        gGaveUp = true;
        WLOG("the radio has not come up in 90 s (stage %u, error %d); the thread keeps trying", nw_wifi_stats.stage, nw_wifi_stats.last_err);
        baldur_wifi_net_failed();
    }
    nw_wifi_status status = {};
    nw_wifi_status_get(&status);
    nw_control_stats control = {};
    nw_wifi_control_stats_get(&control);
    if (gReadyAt) {
        firstScan(now, control);
        watchReceive(now, status.state);
    }
    if (now < nextReport) return;
    nextReport = now + (since(gBegan) < 120000 ? 5000 : 60000);
    report(status, control);
}

// How long to sleep when a round found nothing to do. While no interrupt has proven itself the rings are polled: every millisecond around
// activity and while joining, seldom when idle. The core's timers count in any case.
unsigned idleTime(uint64_t now, uint64_t activeAt)
{
    if (msiTrusted()) return nw_wifi_wait_ms(200);
    unsigned limit = 10;
    nw_wifi_status status = {};
    nw_wifi_status_get(&status);
    if (now - activeAt < 500 || nw_wifi_stats.stage < 4 || nw_wifi_teardown_pending()) limit = 1;
    else if (status.state == NW_STA_UP) limit = 3;
    else if (status.state != NW_STA_OFF && status.state != NW_STA_IDLE) limit = 1;
    nw_wifi_irq_mode(1);                                        // the timers' own answer, not the polling mode's 1
    const unsigned wait = nw_wifi_wait_ms(limit);
    nw_wifi_irq_mode(0);
    return wait;
}

bool bringUp(Endpoint &endpoint)
{
    if (!pcieMap()) return false;
    pcieLook();
    iceland_wcn_power_dump("before");
    if (!dmaInit()) return false;                               // before the chip gets power: a kernel without patch 0114 ends here
    if (!pciePowerUp() || !pcieLinkUp(endpoint)) return false;
    return smmuMap();
}

void run()
{
    Endpoint endpoint = {};
    if (!bringUp(endpoint)) {
        baldur_wifi_net_failed();
        pcieStop("not started");
        return;
    }
    if (gLevel == LinkOnly) {
        char link[96];
        pcieLinkText(link, sizeof link);
        WLOG("the chip answers and its memory path is set: %s. Nothing more at this level; the chip stays on", link);
        return;
    }

    pcieBusMaster();
    nw_wifi_set_platform(&kPlatform);                           // before the socket exists
    const errno_t control = controlStart();
    WLOG("supplicant's socket %s: %d", NW_CONTROL_NAME, control);
    gBoard.bar = reinterpret_cast<void *>(endpoint.bar);
    gBoard.bar_len = endpoint.barBytes;
    gBoard.device_id = static_cast<uint16_t>(endpoint.id >> 16);
    gBoard.msi_cap = static_cast<uint16_t>(endpoint.msiCapability);
    gBoard.irq_base = 1000;
    gBoard.cfg_read = pcieConfigRead;
    gBoard.cfg_write = pcieConfigWrite;
    gBoard.msi_target = platformMessageTarget;
    gBoard.diagnostics = gVerbose;
    gBoard.pci_mrrs = 512;
    (void)msiAttach(kDmaBase);

    step("the ath12k core (firmware goes to the chip)");
    nw_wifi_irq_mode(0);
    if (const int result = nw_wifi_start(&kPlatform, &gBoard)) {
        __atomic_store_n(&gDead, 1u, __ATOMIC_RELEASE);
        WLOG("the core did not start: %d", result);
        baldur_wifi_net_failed();
        pcieStop("the core did not start");
        return;
    }
    nwk_ath12k_debug_mask = gDebugMask;                         // the core's start cleared it
    WLOG("the core runs: stage %u, %llu ms", nw_wifi_stats.stage, since(gBegan));
    uint64_t activeAt = nowMs(), sliceStart = activeAt;
    for (;;) {
        const int busy = nw_wifi_step();
        const uint64_t now = nowMs();
        housekeeping(now);
        if (busy) {
            activeAt = now;
            if (now - sliceStart >= 4) {
                thread_yield_to_preemption();
                sliceStart = nowMs();
            }
            continue;
        }
        if (const unsigned wait = idleTime(now, activeAt)) waitFor(wait);
        sliceStart = nowMs();
    }
}

void worker(void *, wait_result_t)
{
    gWorker = current_thread();
    gBegan = nowMs();
    unsigned verbose = 0;
    (void)PE_parse_boot_argn("log-wifi", &verbose, sizeof verbose);
    (void)PE_parse_boot_argn("baldur-wifi-debug", &gDebugMask, sizeof gDebugMask);
    gVerbose = verbose != 0 || gDebugMask != 0;
    WLOG("start, level %u; firmware %u bytes (%08x), board file %u (%08x), regdb %u (%08x), phy %u, aux %u", gLevel, baldur_wifi_fw_amss_len[0],
         baldur_wifi_fw_amss_len[1], baldur_wifi_fw_bdf_len[0], baldur_wifi_fw_bdf_len[1], baldur_wifi_fw_regdb_len[0], baldur_wifi_fw_regdb_len[1],
         baldur_wifi_fw_m3_len[0], baldur_wifi_fw_aux_len[0]);
    if (gLevel == Look) {
        if (pcieMap()) pcieLook();
        step("PMIC registers (read only)");
        iceland_wcn_power_dump("look");
        (void)smmuLook();
        (void)dmaInit();
        WLOG("look finished; the chip was not switched on");
    } else {
        run();
    }
    if (&boot_log_flush_now) boot_log_flush_now();
    (void)thread_terminate(current_thread());
}

}  // namespace
}  // namespace baldur_wifi

using namespace baldur_wifi;

extern "C" void baldur_wifi_logf(int level, const char *format, ...)
{
    char line[240];
    va_list arguments;
    va_start(arguments, format);
    vsnprintf(line, sizeof line, format, arguments);
    va_end(arguments);
    coreLog(level, line);
}

extern "C" bool baldur_wifi_dead(void) { return dead(); }

extern "C" void baldur_wifi_wake(void)
{
    __atomic_store_n(&gWake, 1u, __ATOMIC_RELEASE);
    thread_wakeup(event_t(&gWake));
}

// The derivation of BaldurMacos27Services/BaldurEthernet.cpp: en0 keeps its address whether Wi-Fi is on or off.
extern "C" void baldur_wifi_mac(uint8_t mac[6])
{
    uint64_t seed = 0x0055463332334254ull;
    if (IORegistryEntry *chosen = IORegistryEntry::fromPath("/chosen", gIODTPlane)) {
        const OSData *id = OSDynamicCast(OSData, chosen->getProperty("unique-chip-id"));
        uint64_t chip = 0;
        if (id && id->getLength() >= sizeof chip) memcpy(&chip, id->getBytesNoCopy(), sizeof chip);
        if (chip) seed = chip;
        chosen->release();
    }
    uint64_t hash = 0xcbf29ce484222325ull;
    for (unsigned i = 0; i < 8; ++i) hash = (hash ^ (seed >> 8 * i & 0xffu)) * 0x100000001b3ull;
    for (unsigned i = 0; i < 6; ++i) mac[i] = static_cast<uint8_t>(hash >> 8 * i);
    mac[0] = static_cast<uint8_t>((mac[0] & 0xfeu) | 0x02u);
}

extern "C" void baldur_wifi_start(void)
{
    static volatile uint32_t started;
    unsigned level = 0;
    if (!PE_parse_boot_argn("baldur-wifi", &level, sizeof level) || level == Off || level > ScanOnly) return;
    if (__atomic_exchange_n(&started, 1u, __ATOMIC_ACQ_REL)) return;
    gLevel = level;
    thread_t thread = nullptr;
    if (kernel_thread_start(worker, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
    else WLOG("no thread");
}

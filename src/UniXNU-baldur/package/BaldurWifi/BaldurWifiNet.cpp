// SPDX-License-Identifier: BSD-2-Clause-Patent
// The network side of the Wi-Fi driver: frames between the radio and en0, and macOS's Apple80211 requests (airportd, the Wi-Fi menu, System
// Settings) as calls into the ath12k core. From UniXNU-sheng package/WifiNet.cpp (its macOS branch) with pieces of UniXNU-iceland
// package/wifi/IcelandWifiNet.cpp; UPSTREAM lists the changes.
//
// The layouts are those IO80211.framework of 26C5035r reads and writes; a field whose meaning is not known stays zero. A request that is
// not handled is refused, so the log shows which ones the framework still wants.
//
// en0 and these requests exist long before the radio works (airportd looks for a Wi-Fi interface once, early): until then the interface
// answers as a switched-on radio that is busy. The core is entered only between baldur_wifi_net_ready and a failure (usable()).
//
// Never logged: network names, hardware and IP addresses, keys. A key is wiped from every copy made here.
#include "BaldurWifiInternal.h"
#include <kern/clock.h>
#include <kern/thread.h>
#include <kern/thread_call.h>
#include <net/ethernet.h>
#include <net/if.h>
#include <net/kpi_interface.h>
extern "C" {
#include <net/bpf.h>
}
#include <netinet/in.h>
#include <pexpert/pexpert.h>
#include <string.h>
#include <sys/errno.h>
#include <sys/kauth.h>
#include <sys/kern_event.h>
#include <sys/kpi_mbuf.h>
#include <sys/proc.h>
#include <sys/socket.h>
#include <sys/systm.h>

#include "nw_abi.h"
#include "WifiScan.h"
#include "WifiScanResult.h"
#include "WifiScanPolicy.h"

static_assert(SHENG_WIFI_SCAN_FREQUENCIES == NW_WIFI_SCAN_FREQUENCIES_MAX, "the frequencies a scan request carries");

extern "C" int baldur_kev_post(struct kev_msg *) __asm__("_kev_post_msg");   // the header declares it without C linkage
extern "C" errno_t ifnet_set_link_quality(ifnet_t, int quality);                // KERNEL_PRIVATE in kpi_interface.h

#define NLOG(format, ...) baldur_wifi_logf(6, "wifi-net: " format, ##__VA_ARGS__)
#define NWARN(format, ...) baldur_wifi_logf(4, "wifi-net: " format, ##__VA_ARGS__)

namespace {

// ---- layouts ----
constexpr unsigned long kSetRequest = 0x802869c8ul;             // SIOCSA80211, _IOW('i', 200, struct apple80211req)
constexpr unsigned long kGetRequest = 0xc02869c9ul;             // SIOCGA80211, _IOWR('i', 201, struct apple80211req)

struct Request {                                                // struct apple80211req
    char interface[16];
    int32_t type, value;
    uint32_t length;
    uint32_t kernel;                                            // padding there; here nonzero: data is a kernel buffer (user client)
    user_addr_t data;
};
static_assert(sizeof(Request) == 40 && offsetof(Request, data) == 32, "request layout");

enum RequestType {
    kSsid = 1, kAuthType = 2, kCipherKey = 3, kChannel = 4, kPowerSave = 5, kTxPower = 7, kRate = 8, kBssid = 9, kScan = 10, kScanResult = 11,
    kCardCaps = 12, kState = 13, kPhyMode = 14, kOpMode = 15, kRssi = 16, kNoise = 17, kPower = 19, kAssociate = 20, kAssociateResult = 21,
    kDisassociate = 22, kSupportedChannels = 27, kLocale = 28, kDeauth = 29, kDriverVersion = 43, kHardwareVersion = 44, kRsnElement = 46,
    kCountryCode = 51, kScanMultiple = 86, kScanCacheClear = 90, kCurrentNetwork = 103, kChannelsInfo = 207, kHardwareChannels = 254,
    kVirtualIfCreate = 94, kVirtualIfDelete = 95, kGatewayAddress = 450,
    kAbortScan = 382, kVirtualIfState = 503, kDeviceTypeInDhcp = 552, kProtocolCleanup = 560, kConnectionId = 563,
};
enum { kScanTypeCached = 3 };                                   // a scan request that wants the results already held
enum EventCode {kEvPowerChanged = 1, kEvSsidChanged = 2, kEvBssidChanged = 3, kEvLinkChanged = 4, kEvAssociateDone = 9, kEvScanDone = 10,
                kEvScanListNew = 15,                            // APPLE80211_M_SCAN_CACHE_UPDATED
                kEvDriverAvailable = 55};
enum JoinResult {kJoinPending = 0, kJoinOk = 1, kJoinFailed = 2, kJoinTimeout = 9, kJoinBadKey = 21};

// Event 9: ten 52-byte access point records, then the result, its validity flag and the address joined.
struct AssociateEvent {
    uint8_t attempts[10][52];
    uint32_t reserved[2], reason, result, hasResult;
    uint8_t joined[6], pad[2];
};
static_assert(sizeof(AssociateEvent) == 548 && offsetof(AssociateEvent, result) == 0x214 && offsetof(AssociateEvent, hasResult) == 0x218 &&
              offsetof(AssociateEvent, joined) == 0x21c, "26C5035r association event");
struct BssidEvent {                                             // event 3: CoreWiFi checks the length and reads the reason
    uint32_t reserved[6], reason;                               // 2 link down, 3 link up after a join
};
static_assert(sizeof(BssidEvent) == 28, "26C5035r bssid event");
struct LinkEvent {                                              // event 4
    uint8_t down, unused0[3];
    int32_t rssi;
    uint16_t snr, noise;
    uint8_t unused1[4], involuntary, unused2[3];
    uint32_t reason, subreason;
    uint8_t unused3[4];
};
static_assert(sizeof(LinkEvent) == 32, "link event");
struct DriverEvent {                                            // event 55
    uint32_t version, flags, available, unused0, reason, subreason;
    uint8_t unused1[0xf8 - 24];
};
static_assert(sizeof(DriverEvent) == 0xf8 && offsetof(DriverEvent, available) == 8, "27.3 driver available event");

struct ChannelList {
    uint32_t version, count;
    sheng_wifi_channel list[401];
    uint32_t unused;
};
static_assert(sizeof(ChannelList) == 4824, "channel list");
constexpr unsigned kChannelMax = 400;
struct ChannelsInfo {                                           // request 207: 10016 bytes
    uint8_t unknown0[12];
    uint16_t count;
    uint8_t unknown1[800];
    uint8_t number[kChannelMax], indoor[kChannelMax], dfs[kChannelMax], passive[kChannelMax], wide40[kChannelMax], wide80[kChannelMax];
    uint8_t unknown2[1602];
    uint32_t flags[kChannelMax];
    uint8_t unknown3[3600];
} __attribute__((packed));
static_assert(sizeof(ChannelsInfo) == 0x2720 && offsetof(ChannelsInfo, count) == 0x0c && offsetof(ChannelsInfo, number) == 0x32e &&
              offsetof(ChannelsInfo, dfs) == 0x64e && offsetof(ChannelsInfo, passive) == 0x7de && offsetof(ChannelsInfo, flags) == 0x12d0,
              "27.3 channels info");

struct JoinNetwork {
    uint32_t nameLength;
    uint8_t name[32], bssid[6], unused[2];
    uint32_t keyVersion, keyLength, keyCipher;
    uint16_t keyFlags, keyIndex;
    uint8_t key[64];
};
struct JoinRequest {                                            // 26C5035r: 656 bytes, version 1
    uint32_t version;
    uint16_t mode, unused;
    uint32_t authLower, authUpper;
    JoinNetwork network;
    uint8_t rest[0x290 - 0x8c];
};
struct OldJoinRequest {                                         // 592 bytes, version 1, 16-bit authentication fields
    uint32_t version;
    uint16_t mode, authLower, authUpper, unused;
    JoinNetwork network;
    uint8_t rest[0x250 - 0x88];
};
static_assert(sizeof(JoinNetwork) == 0x7c && offsetof(JoinNetwork, keyLength) == 0x30 && offsetof(JoinNetwork, keyCipher) == 0x34 &&
              offsetof(JoinNetwork, key) == 0x3c, "the network of an association request");
static_assert(sizeof(JoinRequest) == 656 && offsetof(JoinRequest, network) == 0x10, "association request");
static_assert(sizeof(OldJoinRequest) == 592 && offsetof(OldJoinRequest, network) == 0x0c, "older association request");
static_assert(sizeof(sheng_wifi_scan_result) == SHENG_WIFI_SCAN_RESULT_BYTES && offsetof(sheng_wifi_scan_result, ssid_length) == 0x60 &&
              offsetof(sheng_wifi_scan_result, age_ms) == 0x84 && offsetof(sheng_wifi_scan_result, elements) == SHENG_WIFI_SCAN_ELEMENTS &&
              offsetof(sheng_wifi_scan_result, timestamp) == SHENG_WIFI_SCAN_TIMESTAMP, "scan result");

// ---- state ----
enum Radio : uint32_t {RadioNone, RadioReady, RadioFailed};
volatile uint32_t gRadio;
volatile bool gAttached;                                        // en0 is this driver's
ifnet_t volatile gInterface;                                    // null until the network configuration has named en0
uint8_t gMac[6];                                                // the radio's
uint64_t gReadyMs, gLinkUpMs;                                   // on the clock that counts sleep
bool gHardwareSums;                                             // boot argument wifi-hw-csum=1
bool gPower = true;                                             // what macOS wants
bool gLinkHidden;                                               // a requested disconnect drains: the old network is no longer shown
bool gKeyed;                                                    // the last join had a key
bool gNewJoinLayout, gJoinWaits;
int gJoinResult = kJoinPending;
uint32_t gConnection, gPowerSaveMode;
unsigned gScanCursor, gScanning, gResultsLogged;
uint64_t gScanSinceMs;                                          // the start of a scan on the air whose networks macOS has not read yet; 0: none
uint64_t gScanHeard;                                            // the scan (its gScanSinceMs) of which macOS has read a network heard since its start
sheng_wifi_air gAir;                                            // when each channel was last scanned (WifiScanPolicy.h)
thread_call_t gCachedScan;

mbuf_t gRxHead, gRxTail, gRxSpare;                              // worker thread only
mbuf_t gRxSpareParked;                                          // the same spare packets between two batches
uint32_t gRxCount, gRxBytes, gRxBatches, gRxLargestBatch;
uint32_t gRxFrames, gRxRefused, gRxNoBuffer, gRxChains, gRxLongest;
int gRxLastError;
uint32_t gTxFrames, gTxRefused;

// An access point that took us in and then never sent a packet: another one of the same network is tried before it for ten minutes.
struct Deaf {
    uint8_t bssid[6];
    uint64_t untilMs;
} gDeaf[4];
uint8_t gJoinedTo[6];
uint32_t gRxAtJoin, gTxAtJoin, gJoinMhz;                        // gJoinMhz: boot argument baldur-wifi-mhz, for tests: join only there

uint64_t bootMs()
{
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(mach_continuous_time(), &ns);
    return ns / 1000000;
}

bool usable() { return __atomic_load_n(&gRadio, __ATOMIC_ACQUIRE) == RadioReady && !baldur_wifi_dead(); }

ifnet_t interface()
{
    ifnet_t en0 = gInterface;
    if (!en0 && gAttached) gInterface = en0 = baldur_wifi_ethernet_ifnet();
    return en0;
}

void wipe(void *memory, size_t bytes)
{
    memset(memory, 0, bytes);
    __asm__ volatile("" : : "r"(memory) : "memory");            // the compiler may not drop the memset
}

// ---- events to the framework: vendor Apple, class IEEE 802.11 (6), subclass 1, the interface's name first ----
void postEvent(uint32_t code, const void *payload = nullptr, size_t length = 0)
{
    char name[16] = "en0";
    kev_msg message = {};
    message.vendor_code = KEV_VENDOR_APPLE;
    message.kev_class = 6;
    message.kev_subclass = 1;
    message.event_code = code;
    message.dv[0].data_length = sizeof name;
    message.dv[0].data_ptr = name;
    message.dv[1].data_length = static_cast<uint32_t>(length);
    message.dv[1].data_ptr = const_cast<void *>(payload);
    const int error = baldur_kev_post(&message);
    if ((code != kEvScanDone && code != kEvScanListNew) || error) NLOG("event %u -> %d", code, error);
}

void postDriverAvailable(bool available)
{
    DriverEvent event = {};
    event.available = available;
    postEvent(kEvDriverAvailable, &event, sizeof event);
}

void postLink(bool up)
{
    gLinkUpMs = up ? bootMs() : 0;
    baldur_wifi_ethernet_link(up);                              // the family sets the interface's flags and posts the stack's own events
}

// configd's LinkQuality of en0, which apsd and Network.framework go by; the family sets it for wired media only. Good from -75 dBm, where macOS
// starts to roam, poor down to -82 dBm, minimally viable below. Never 10 (bad): TCP may then give its connections up.
void setQuality(bool up, int signal)
{
    const int quality = !up ? -2 : signal >= 0 ? -1 : signal >= -75 ? 100 : signal >= -82 ? 50 : 20;    // -2: off, -1: unknown
    if (ifnet_t en0 = baldur_wifi_ethernet_ifnet()) (void)ifnet_set_link_quality(en0, quality);         // does nothing when it is the same
}

void postLinkDown(bool involuntary, int reason)
{
    postLink(false);
    setQuality(false, 0);
    memset(&gAir, 0, sizeof gAir);
    LinkEvent event = {};
    event.down = 1;
    event.involuntary = involuntary;
    event.reason = static_cast<uint32_t>(reason);
    postEvent(kEvLinkChanged, &event, sizeof event);
    postEvent(kEvSsidChanged);
    BssidEvent bssid = {};
    bssid.reason = 2;
    postEvent(kEvBssidChanged, &bssid, sizeof bssid);
}

void postLinkQuality(int signal)
{
    setQuality(true, signal);
    LinkEvent event = {};
    event.rssi = signal;
    event.noise = static_cast<uint16_t>(-95);
    event.snr = static_cast<uint16_t>(signal > -95 && signal < 0 ? signal + 95 : 0);
    postEvent(kEvLinkChanged, &event, sizeof event);
}

void postJoinResult()
{
    if (!gNewJoinLayout) return postEvent(kEvAssociateDone);
    nw_wifi_status status = {};
    nw_wifi_status_get(&status);
    AssociateEvent event = {};
    event.result = static_cast<uint32_t>(gJoinResult);
    event.hasResult = 1;
    memcpy(event.attempts[0], status.bssid, sizeof status.bssid);
    memcpy(event.joined, status.bssid, sizeof status.bssid);
    postEvent(kEvAssociateDone, &event, sizeof event);
}

// ---- what macOS sees of the station: idle without a radio, while it is off and while a requested disconnect drains ----
void visibleStatus(nw_wifi_status &status)
{
    memset(&status, 0, sizeof status);
    status.state = NW_STA_IDLE;
    if (!usable()) return;
    nw_wifi_status now = {};
    nw_wifi_status_get(&now);
    if (gPower && gLinkHidden && now.state < NW_STA_AUTH && !nw_wifi_teardown_pending()) gLinkHidden = false;
    if (gPower && !gLinkHidden) status = now;
}

void disconnect(bool involuntary = false, int reason = 0)
{
    if (!usable()) return;
    const bool waits = __atomic_exchange_n(&gJoinWaits, false, __ATOMIC_ACQ_REL);
    gLinkHidden = true;
    gJoinResult = kJoinFailed;
    nw_wifi_disconnect();
    baldur_wifi_wake();
    postLinkDown(involuntary, reason);                          // the core does not report a disconnect that was asked for
    if (waits) postJoinResult();
}

// Requests run on the caller's thread: a join must not replace the core's one waiting disconnect before the worker has carried it out.
int waitForDisconnect()
{
    baldur_wifi_wake();
    for (unsigned waited = 0; waited < 2000; waited += 10) {
        if (!usable()) return ENETDOWN;
        nw_wifi_status status = {};
        nw_wifi_status_get(&status);
        if (status.state < NW_STA_AUTH && !nw_wifi_teardown_pending()) {
            gLinkHidden = false;
            return 0;
        }
        IOSleep(10);
    }
    NWARN("the last disconnect is not through after 2 s");
    return ETIMEDOUT;
}

// ---- what the core reports (worker thread; these must not block) ----
void onScanDone()
{
    gScanCursor = 0;
    __atomic_store_n(&gScanning, 0u, __ATOMIC_RELEASE);
    postEvent(kEvScanDone);
}
void cachedScanDone(thread_call_param_t, thread_call_param_t)   // an answer from memory: a scan of the radio may be under way beside it
{
    gScanCursor = 0;
    postEvent(kEvScanDone);
}

// airportd has read the whole list. If a scan on the air added to it, CoreWiFi's clients are told, once for each scan: locationd waits for this
// event and otherwise asks for scans of its own. A scan that heard nothing says nothing, and a list answered from memory (gCachedScan) is no
// scan. After Ath12kWifi 73de387 and UniXNU-sheng pull request 328, which report it as a scan ends.
void scanListRead()
{
    uint64_t since = __atomic_load_n(&gScanSinceMs, __ATOMIC_ACQUIRE);
    if (!since || __atomic_load_n(&gScanning, __ATOMIC_ACQUIRE)) return;     // read while a scan runs: its end counts
    // Only the scan looked at is taken: a newer one that began meanwhile keeps its own mark.
    if (!__atomic_compare_exchange_n(&gScanSinceMs, &since, 0ull, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return;
    if (__atomic_load_n(&gScanHeard, __ATOMIC_ACQUIRE) != since) return;
    static unsigned logged;
    if (logged < 3) {
        ++logged;
        NLOG("macOS is told that a scan renewed the list of networks");
    }
    postEvent(kEvScanListNew);
}

void onJoinDone(int result)
{
    if (!gPower || gLinkHidden) {
        NLOG("a join ended (%d) after a disconnect was asked for", result);
        return;
    }
    nw_wifi_status status = {};
    nw_wifi_status_get(&status);
    if (result == NW_RES_OK && status.state != NW_STA_UP) return;
    gJoinResult = result == NW_RES_OK ? kJoinOk : result == NW_RES_BAD_KEY ? kJoinBadKey : result == NW_RES_TIMEOUT ? kJoinTimeout : kJoinFailed;
    const bool waits = __atomic_exchange_n(&gJoinWaits, false, __ATOMIC_ACQ_REL);
    NLOG("join ended: %d (0 joined, 1 not found, 2 timeout, 3 refused, 4 wrong password, 5 unsupported, 6 failed), %u MHz %d dBm", result,
         status.freq_mhz, status.signal_dbm);
    if (result == NW_RES_OK && ++gConnection == 0) gConnection = 1;
    if (result == NW_RES_OK) {
        memcpy(gJoinedTo, status.bssid, sizeof gJoinedTo);
        gRxAtJoin = gRxFrames;
        gTxAtJoin = gTxFrames;
    }
    postLink(result == NW_RES_OK);
    if (waits) postJoinResult();
    if (result != NW_RES_OK) return;
    postEvent(kEvSsidChanged);
    BssidEvent bssid = {};
    bssid.reason = 3;
    postEvent(kEvBssidChanged, &bssid, sizeof bssid);
    postLinkQuality(status.signal_dbm);
}

void markDeaf();

void onLinkLost(int reason)
{
    NLOG("link lost: reason %d", reason);
    if (gRxFrames == gRxAtJoin) markDeaf();
    gJoinResult = kJoinFailed;
    postLinkDown(true, reason);
}

void onLinkUpdate(const nw_wifi_status *status)
{
    if (!gPower || gLinkHidden || status->state != NW_STA_UP) return;
    if (status->tx_rate_100kbps) baldur_wifi_ethernet_speed(status->tx_rate_100kbps * 100000ull);
    if (status->signal_dbm < 0) postLinkQuality(status->signal_dbm);
}

// ---- kinds of traffic: counts, and the steps of the address configuration without any address ----
struct Kinds {
    uint32_t arp, ip4, dhcp, ip6, other;
} gKindsIn, gKindsOut;

// bytes: the frame's start, as much as is held.
void noteFrame(const uint8_t *bytes, size_t held, bool out)
{
    Kinds &kinds = out ? gKindsOut : gKindsIn;
    const unsigned type = held >= 14 ? bytes[12] << 8 | bytes[13] : 0;
    if (type == 0x0806) {
        ++kinds.arp;
        return;
    }
    if (type == 0x86dd) {
        ++kinds.ip6;
        return;
    }
    if (type != 0x0800 || held < 34) {
        ++kinds.other;
        return;
    }
    ++kinds.ip4;
    const uint8_t *ip = bytes + 14;
    const size_t header = (ip[0] & 15) * 4u;
    if (ip[9] != 17 || held < 14 + header + 8) return;
    const uint8_t *udp = ip + header;
    const unsigned from = udp[0] << 8 | udp[1], to = udp[2] << 8 | udp[3];
    if ((from != 67 && from != 68) || (to != 67 && to != 68)) return;
    ++kinds.dhcp;
    const uint8_t *message = udp + 8;
    const size_t size = held - static_cast<size_t>(message - bytes);
    static unsigned logged[2];
    if (size < 240 || logged[out] >= 24) return;
    ++logged[out];
    unsigned kind = 0, router = 0, server = 0;
    for (size_t at = 240; at + 2 <= size && message[at] != 255; at += message[at] ? 2u + message[at + 1] : 1u) {
        if (message[at] == 53 && at + 2 < size) kind = message[at + 2];
        router |= message[at] == 3;
        server |= message[at] == 6;
    }
    NLOG("dhcp %s: type %u (1 discover, 2 offer, 3 request, 5 ack, 6 refused)%s%s", out ? "sent" : "received", kind,
         !out && router ? ", with a router" : "", !out && server ? ", with a name server" : "");
}

void noteOutgoing(mbuf_t packet, size_t length)
{
    if (mbuf_len(packet) >= length) return noteFrame(static_cast<const uint8_t *>(mbuf_data(packet)), length, true);
    uint8_t start[640];
    const size_t peek = length < 64 ? length : 64;
    if (mbuf_copydata(packet, 0, peek, start)) return;
    // An unfragmented UDP packet without IP options from the DHCP client's port: the message itself is wanted too.
    const bool dhcp = peek >= 42 && start[12] == 8 && !start[13] && start[14] == 0x45 && start[23] == 17 && !start[34] && start[35] == 68;
    const size_t more = length < sizeof start ? length : sizeof start;
    const bool whole = dhcp && !mbuf_copydata(packet, 0, more, start);
    noteFrame(start, whole ? more : peek, true);
}

// ---- received frames ----
void freeList(mbuf_t list)
{
    while (list) {
        mbuf_t packet = list;
        list = mbuf_nextpkt(packet);
        mbuf_setnextpkt(packet, nullptr);
        mbuf_freem(packet);
    }
}

void onReceiveFlush()
{
    if (gRxHead) {
        mbuf_t packets = gRxHead;
        const uint32_t count = gRxCount, bytes = gRxBytes;
        gRxHead = gRxTail = nullptr;
        gRxCount = gRxBytes = 0;
        ++gRxBatches;
        if (count > gRxLargestBatch) gRxLargestBatch = count;
        const ifnet_t en0 = interface();                        // not null: the frames were made for it
        const errno_t error = ifnet_input(en0, packets, nullptr);
        if (error) {
            gRxRefused += count;
            gRxLastError = error;
        } else {
            // The family's interface has a host-only nexus: the stack's input path does not count for it (UniXNU-sheng).
            ifnet_stat_increment_in(en0, count, bytes, 0);
            gRxFrames += count;
        }
    }
    // What is left of a refill waits for the next batch; releaseSpares frees it when none comes.
    if (gRxSpare) {
        freeList(__atomic_exchange_n(&gRxSpareParked, gRxSpare, __ATOMIC_ACQ_REL));
        gRxSpare = nullptr;
    }
}

// Once a second, on the traffic thread.
void releaseSpares()
{
    static uint32_t seen;
    const uint32_t batches = gRxBatches;
    if (batches == seen) freeList(__atomic_exchange_n(&gRxSpareParked, static_cast<mbuf_t>(nullptr), __ATOMIC_ACQ_REL));
    seen = batches;
}

mbuf_t allocatePacket(size_t length)
{
    if (length <= 2048) {
        if (!gRxSpare) gRxSpare = __atomic_exchange_n(&gRxSpareParked, static_cast<mbuf_t>(nullptr), __ATOMIC_ACQ_REL);
        if (!gRxSpare) {
            unsigned chunks = 1;
            if (mbuf_allocpacket_list(64, MBUF_DONTWAIT, 2048, &chunks, &gRxSpare)) gRxSpare = nullptr;
        }
        if (gRxSpare) {
            mbuf_t packet = gRxSpare;
            gRxSpare = mbuf_nextpkt(packet);
            mbuf_setnextpkt(packet, nullptr);
            return packet;
        }
    }
    mbuf_t packet = nullptr;
    return mbuf_allocpacket(MBUF_DONTWAIT, length, nullptr, &packet) ? nullptr : packet;
}

// The radio's verdict on the checksums (wifi-hw-csum=1 only): plain TCP and UDP packets need no second look.
void applyChecksums(mbuf_t packet, const uint8_t *frame, size_t held, size_t length, uint32_t flags)
{
    if (!gHardwareSums || !(flags & NW_CSUM_RX_VALID) || held < 34) return;
    constexpr mbuf_csum_performed_flags_t ipGood = MBUF_CSUM_DID_IP | MBUF_CSUM_IP_GOOD, dataGood = MBUF_CSUM_DID_DATA | MBUF_CSUM_PSEUDO_HDR;
    const unsigned type = frame[12] << 8 | frame[13];
    const uint8_t *ip = frame + 14;
    if (type == 0x0800) {
        const unsigned total = ip[2] << 8 | ip[3], fragment = (ip[6] << 8 | ip[7]) & 0x3fff;
        if (ip[0] != 0x45 || fragment || total < 20 || 14 + total > length) return;
        const bool tcp = ip[9] == 6 && total >= 40, udp = ip[9] == 17 && total >= 28 && held >= 42 && (frame[40] | frame[41]);
        mbuf_set_csum_performed(packet, tcp || udp ? ipGood | dataGood : ipGood, tcp || udp ? 0xffff : 0);
    } else if (type == 0x86dd && held >= 62) {
        const unsigned payload = ip[4] << 8 | ip[5];
        if (ip[0] >> 4 != 6 || 54 + payload > length) return;
        if ((ip[6] == 6 && payload >= 20) || (ip[6] == 17 && payload >= 8 && (frame[60] | frame[61])))
            mbuf_set_csum_performed(packet, dataGood, 0xffff);
    }
}

void onReceiveEx(void *context, size_t length, nw_packet_reader reader, uint32_t flags)
{
    const ifnet_t en0 = interface();
    if (!en0 || length < 14 || length > 16000) return;
    // Two bytes in front put the IP header on a 4-byte boundary. A long frame may come back as a chain: every buffer gets what fits in it.
    constexpr size_t align = 2;
    mbuf_t packet = allocatePacket(length + align);
    if (!packet && gRxHead) {
        onReceiveFlush();                                       // the stack gets what is there and may free some
        packet = allocatePacket(length + align);
    }
    if (!packet) {
        ++gRxNoBuffer;
        return;
    }
    if (length > gRxLongest) gRxLongest = static_cast<uint32_t>(length);
    if (mbuf_next(packet)) ++gRxChains;
    size_t done = 0;
    bool first = true;
    for (mbuf_t part = packet; part && done < length; part = mbuf_next(part)) {
        size_t room = mbuf_maxlen(part) - mbuf_leadingspace(part);
        if (first) {
            if (room < align + 14) break;
            if (mbuf_setdata(part, static_cast<uint8_t *>(mbuf_datastart(part)) + mbuf_leadingspace(part) + align, 0)) break;
            room -= align;
        }
        const size_t take = length - done < room ? length - done : room;
        if (reader(context, done, mbuf_data(part), take)) break;
        mbuf_setlen(part, take);
        done += take;
        first = false;
    }
    if (done != length) {
        ++gRxNoBuffer;
        mbuf_freem(packet);
        return;
    }
    const uint8_t *frame = static_cast<const uint8_t *>(mbuf_data(packet));
    const size_t held = mbuf_len(packet);
    noteFrame(frame, held, false);
    mbuf_pkthdr_setlen(packet, length);
    mbuf_pkthdr_setrcvif(packet, en0);
    applyChecksums(packet, frame, held, length, flags);
    bpf_tap_in(en0, DLT_EN10MB, packet, nullptr, 0);            // macOS's own ARP check of the router reads /dev/bpf
    mbuf_pkthdr_setheader(packet, mbuf_data(packet));           // the stack wants the Ethernet header apart from the payload
    mbuf_adj(packet, 14);
    if (gRxTail) mbuf_setnextpkt(gRxTail, packet);
    else gRxHead = packet;
    gRxTail = packet;
    ++gRxCount;
    gRxBytes += static_cast<uint32_t>(length);
    if (gRxCount >= 128) onReceiveFlush();
}
void onReceivePacket(void *context, size_t length, nw_packet_reader reader) { onReceiveEx(context, length, reader, 0); }
int readFlat(void *context, size_t offset, void *destination, size_t length)
{
    memcpy(destination, static_cast<uint8_t *>(context) + offset, length);
    return 0;
}
void onReceive(const uint8_t *frame, size_t length) { onReceiveEx(const_cast<uint8_t *>(frame), length, readFlat, 0); }

const nw_wifi_events kEvents = {onScanDone, onJoinDone, onLinkLost, onReceive, onReceiveFlush, onReceivePacket, onLinkUpdate, onReceiveEx};

// ---- frames to send: any thread; the packet is consumed, the answer is an errno (ENOBUFS: try again) ----
int readPacket(void *context, size_t offset, void *destination, size_t length)
{
    return mbuf_copydata(static_cast<mbuf_t>(context), offset, length, destination);
}
void releasePacket(void *context) { mbuf_freem(static_cast<mbuf_t>(context)); }

int transmit(mbuf_t packet)
{
    const ifnet_t en0 = interface();
    const size_t length = mbuf_pkthdr_len(packet);
    int error = ENOBUFS;
    if (length < 14 || length > 2000) {
        error = EINVAL;
    } else if (usable()) {
        noteOutgoing(packet, length);
        uint32_t sums = 0;
        if (gHardwareSums) {
            mbuf_csum_request_flags_t wanted = 0;
            uint32_t value = 0;
            mbuf_get_csum_requested(packet, &wanted, &value);
            sums = (wanted & MBUF_CSUM_REQ_TCP ? NW_CSUM_TX_TCP4 : 0u) | (wanted & MBUF_CSUM_REQ_UDP ? NW_CSUM_TX_UDP4 : 0u) |
                   (wanted & MBUF_CSUM_REQ_TCPIPV6 ? NW_CSUM_TX_TCP6 : 0u) | (wanted & MBUF_CSUM_REQ_UDPIPV6 ? NW_CSUM_TX_UDP6 : 0u);
        }
        int wake = 0;
        const int result = nw_wifi_tx_packet_ex(packet, length, readPacket, releasePacket, sums, &wake);
        if (!result) {
            __atomic_fetch_add(&gTxFrames, 1u, __ATOMIC_RELAXED);
            if (en0) ifnet_stat_increment_out(en0, 1, static_cast<uint32_t>(length), 0);
            if (wake) baldur_wifi_wake();
            return 0;
        }
        error = result == -12 ? ENOMEM : result == -22 ? EINVAL : ENOBUFS;   // the core answers with Linux numbers
    }
    __atomic_fetch_add(&gTxRefused, 1u, __ATOMIC_RELAXED);
    mbuf_freem(packet);
    if (en0) ifnet_stat_increment_out(en0, 0, 0, 1);
    return error;
}

// ---- Apple80211: data in and out ----
int copyOut(const Request &rq, const void *source, size_t size)
{
    if (!rq.length || !rq.data) return EINVAL;
    const size_t bytes = rq.length < size ? rq.length : size;
    if (!rq.kernel) return copyout(source, rq.data, bytes);
    memcpy(reinterpret_cast<void *>(rq.data), source, bytes);
    return 0;
}
int copyIn(const Request &rq, void *destination, size_t size)
{
    memset(destination, 0, size);
    if (!rq.data) return EINVAL;
    const size_t bytes = rq.length < size ? rq.length : size;
    if (!rq.kernel) return copyin(rq.data, destination, bytes);
    memcpy(destination, reinterpret_cast<const void *>(rq.data), bytes);
    return 0;
}
// A get without a buffer takes the one value in the request itself, one with a buffer gets {version, value}.
int answerValue(Request &rq, uint32_t value)
{
    if (!rq.length || !rq.data) {
        rq.value = static_cast<int32_t>(value);
        return 0;
    }
    const uint32_t words[2] = {1, value};
    return copyOut(rq, words, sizeof words);
}
// The raw bytes, their number in the request's length.
int answerBytes(Request &rq, const void *source, uint32_t size)
{
    if (!rq.data) return EINVAL;
    if (!size) {
        rq.length = 0;
        return 0;
    }
    const int error = copyOut(rq, source, size);
    rq.length = size;
    return error;
}

// ---- channels and networks ----
void fillChannel(sheng_wifi_channel &channel, uint32_t mhz)
{
    channel.version = 1;
    channel.channel = mhz >= 5955 ? (mhz - 5950) / 5 : mhz >= 4900 ? (mhz - 5000) / 5 : mhz == 2484 ? 14 :
                      mhz >= 2412 && mhz <= 2472 ? (mhz - 2407) / 5 : 0;
    channel.flags = (mhz >= 5925 ? 0x2000u : mhz >= 4900 ? SHENG_WIFI_CHANNEL_5GHZ : SHENG_WIFI_CHANNEL_2GHZ) | 0x2u;   // 20 MHz wide
}
constexpr uint32_t kChannelActive = 0x80, kChannelRadar = 0x100;
bool radarChannel(uint32_t mhz) { return (mhz >= 5260 && mhz <= 5320) || (mhz >= 5500 && mhz <= 5720); }

int networksHeld() { return usable() ? nw_wifi_bss_count() : 0; }
bool networkHeld(int index, nw_bss_info &network)
{
    if (!usable() || nw_wifi_bss_get(index, &network)) return false;
    if (network.ie_len > sizeof network.ie) network.ie_len = sizeof network.ie;
    if (network.ssid_len > sizeof network.ssid) network.ssid_len = sizeof network.ssid;
    return true;
}

void markDeaf()
{
    const uint64_t now = bootMs();
    Deaf *place = &gDeaf[0];
    for (Deaf &entry : gDeaf) {
        if (!memcmp(entry.bssid, gJoinedTo, sizeof gJoinedTo)) {
            place = &entry;
            break;
        }
        if (entry.untilMs < place->untilMs) place = &entry;
    }
    memcpy(place->bssid, gJoinedTo, sizeof gJoinedTo);
    place->untilMs = now + 600000;
}

bool isDeaf(const uint8_t bssid[6])
{
    const uint64_t now = bootMs();
    for (const Deaf &entry : gDeaf)
        if (entry.untilMs > now && !memcmp(entry.bssid, bssid, sizeof entry.bssid)) return true;
    return false;
}

// The strongest access point of a network that is not deaf. False: leave the choice to the radio, there is no reason to interfere.
bool choose(const uint8_t *name, size_t length, nw_bss_info &best)
{
    bool found = false, interfere = gJoinMhz != 0;
    for (int i = 0, held = networksHeld(); i < held; ++i) {
        nw_bss_info network = {};
        if (!networkHeld(i, network) || network.ssid_len != length || memcmp(network.ssid, name, length)) continue;
        if (isDeaf(network.bssid)) {
            interfere = true;
            continue;
        }
        if ((gJoinMhz && network.freq_mhz != gJoinMhz) || (found && network.signal_dbm <= best.signal_dbm)) continue;
        best = network;
        found = true;
    }
    return found && interfere;
}

unsigned collectChannels(uint32_t mhz[kChannelMax])
{
    static const uint16_t known[] = {
        2412, 2417, 2422, 2427, 2432, 2437, 2442, 2447, 2452, 2457, 2462, 2467, 2472,           // 1-13
        5180, 5200, 5220, 5240, 5260, 5280, 5300, 5320,                                         // 36-64
        5500, 5520, 5540, 5560, 5580, 5600, 5620, 5640, 5660, 5680, 5700, 5720,                 // 100-144
        5745, 5765, 5785, 5805, 5825,                                                           // 149-165
    };
    unsigned count = 0;
    for (const uint16_t frequency : known) mhz[count++] = frequency;
    for (int i = 0, held = networksHeld(); i < held && count < kChannelMax; ++i) {
        nw_bss_info network = {};
        if (!networkHeld(i, network) || network.freq_mhz < 2400 || network.freq_mhz > 5900) continue;
        bool seen = false;
        for (unsigned k = 0; k < count && !seen; ++k) seen = mhz[k] == network.freq_mhz;
        if (!seen) mhz[count++] = network.freq_mhz;
    }
    return count;
}

// The country the strongest access point announces (802.11d, element 7); Android runs this tablet as CN.
void country(char code[3])
{
    code[0] = 'C';
    code[1] = 'N';
    code[2] = 0;
    int best = -200;
    for (int i = 0, held = networksHeld(); i < held; ++i) {
        nw_bss_info network = {};
        if (!networkHeld(i, network) || network.signal_dbm <= best) continue;
        for (unsigned at = 0; at + 2 <= network.ie_len && at + 2u + network.ie[at + 1] <= network.ie_len; at += 2u + network.ie[at + 1]) {
            const uint8_t *element = network.ie + at;
            if (element[0] != 7 || element[1] < 2) continue;
            if (element[2] >= 'A' && element[2] <= 'Z' && element[3] >= 'A' && element[3] <= 'Z') {
                code[0] = static_cast<char>(element[2]);
                code[1] = static_cast<char>(element[3]);
                best = network.signal_dbm;
            }
            break;
        }
    }
}

void fillResult(sheng_wifi_scan_result &result, const nw_bss_info &network, uint32_t requestBytes)
{
    memset(&result, 0, sizeof result);
    result.version = 1;
    fillChannel(result.ch, network.freq_mhz);
    result.noise_known = 1;
    result.noise = -95;
    result.rssi = network.signal_dbm;
    result.snr = static_cast<int16_t>(network.signal_dbm + 95);
    result.beacon_interval = network.beacon_int;
    result.capability = network.caps;
    memcpy(result.bssid, network.bssid, sizeof result.bssid);
    result.ssid_length = network.ssid_len;
    memcpy(result.ssid, network.ssid, sizeof result.ssid);
    uint64_t now = 0;
    absolutetime_to_nanoseconds(mach_continuous_time(), &now);
    sheng_wifi_scan_result_stamp(&result, network.ie, network.ie_len, network.age_ms, now, requestBytes);
}

// ---- Apple80211: sets ----
int setPower(const Request &rq)
{
    uint32_t words[6];
    if (copyIn(rq, words, sizeof words)) return EFAULT;
    const bool wanted = words[2] != 0;
    // airportd repeats a stored "off" when it first meets a radio (this macOS had none so far): that one is not carried out. The user's
    // own "off" is, from 25 s after the radio came up or once "on" was seen.
    static bool sawOn, ignoredOnce;
    if (wanted) sawOn = true;
    const uint32_t radio = __atomic_load_n(&gRadio, __ATOMIC_ACQUIRE);
    if (!wanted && !sawOn && !ignoredOnce && (radio == RadioNone || (radio == RadioReady && bootMs() - gReadyMs < 25000))) {
        ignoredOnce = true;
        NLOG("power off at start-up not carried out (once)");
        postEvent(kEvPowerChanged);
        return 0;
    }
    nw_wifi_status status = {};
    const bool live = usable();
    if (live) nw_wifi_status_get(&status);
    const bool same = wanted == gPower && (!live || !wanted || status.state != NW_STA_OFF);
    NLOG("power %s%s", wanted ? "on" : "off", same ? " (unchanged)" : live ? "" : " (kept for the radio)");
    if (!same) {
        if (!wanted) disconnect();
        gPower = wanted;
        if (live) {
            nw_wifi_power(wanted);
            baldur_wifi_wake();
        }
        baldur_wifi_awdl_radio();
    }
    postEvent(kEvPowerChanged);
    return 0;
}

int startScan(const Request &rq, uint8_t *scratch, size_t scratchBytes)
{
    if (!gPower) return ENETDOWN;
    if (!usable()) return __atomic_load_n(&gRadio, __ATOMIC_ACQUIRE) == RadioNone ? EBUSY : ENETDOWN;
    nw_wifi_status status = {};
    if (gLinkHidden) {
        nw_wifi_status_get(&status);
        if (status.state >= NW_STA_AUTH || nw_wifi_teardown_pending()) return EBUSY;
        gLinkHidden = false;
    }
    visibleStatus(status);
    // The channels asked for go with it: a scan of every band takes longer than macOS waits (WifiScan.h).
    uint32_t nameLength = 0, scanType = 0, frequencies = 0, mhz[SHENG_WIFI_SCAN_FREQUENCIES];
    const uint8_t *name = nullptr;
    if (rq.type == kScan) {
        constexpr uint32_t read = SHENG_WIFI_SCAN_ONE_CHANNELS + SHENG_WIFI_SCAN_CHANNELS_READ * SHENG_WIFI_SCAN_CHANNEL_ENTRY;
        if (scratchBytes < read || copyIn(rq, scratch, read)) return EFAULT;
        memcpy(&nameLength, scratch + 16, 4);
        name = scratch + 20;
        memcpy(&scanType, scratch + 0x34, 4);
        frequencies = sheng_wifi_scan_frequencies(scratch, rq.length < read ? rq.length : read, SHENG_WIFI_SCAN_ONE_CHANNEL_COUNT,
                                                  SHENG_WIFI_SCAN_ONE_CHANNELS, mhz);
    } else {
        constexpr uint32_t read = SHENG_WIFI_SCAN_MULTIPLE_CHANNELS + SHENG_WIFI_SCAN_CHANNELS_READ * SHENG_WIFI_SCAN_CHANNEL_ENTRY;
        constexpr uint32_t namesAt = (read + 15) & ~15u;
        if (scratchBytes < namesAt + sizeof(sheng_wifi_scan_multiple) || copyIn(rq, scratch, read)) return EFAULT;
        sheng_wifi_scan_multiple *names = reinterpret_cast<sheng_wifi_scan_multiple *>(scratch + namesAt);
        const uint32_t held = rq.length < read ? rq.length : read;
        if (sheng_wifi_scan_multiple_parse(scratch, held, names)) return EINVAL;
        frequencies = sheng_wifi_scan_frequencies(scratch, held, SHENG_WIFI_SCAN_MULTIPLE_CHANNEL_COUNT, SHENG_WIFI_SCAN_MULTIPLE_CHANNELS, mhz);
        scanType = names->scan_type;
        sheng_wifi_scan_multiple_target(names, &name, &nameLength);
    }
    const int held = nw_wifi_bss_count();
    static unsigned logged;
    if (logged < 12) {
        ++logged;
        NLOG("scan asked for: type %u, %s, %u channels, %d networks held", scanType, nameLength ? "one name" : "every name", frequencies, held);
    }
    if (scanType == kScanTypeCached && held > 0) {
        gScanCursor = 0;
        return 0;
    }
    // During a join and on a fresh link the radio stays on its channel, or the handshake and the DHCP answers are missed; later a scan goes
    // on the air unless its channels were just there (WifiScanPolicy.h). Otherwise the networks held are the answer, after the time a
    // short scan takes: answered at once, airportd asks again straight away.
    const uint64_t now = bootMs();
    if (status.state != NW_STA_UP) gLinkUpMs = 0;
    else if (!gLinkUpMs) gLinkUpMs = now;
    const sheng_wifi_link link = status.state == NW_STA_UP ? ShengWifiLinkUp : status.state >= NW_STA_AUTH ? ShengWifiLinkJoining : ShengWifiLinkNone;
    if (gCachedScan && !sheng_wifi_scan_on_air(&gAir, link, now - gLinkUpMs, held > 0, mhz, frequencies, now)) {
        gScanCursor = 0;
        uint64_t deadline;
        clock_interval_to_deadline(2000, kMillisecondScale, &deadline);
        thread_call_enter_delayed(gCachedScan, deadline);
        return 0;
    }
    const bool merged = __atomic_exchange_n(&gScanning, 1u, __ATOMIC_ACQ_REL) != 0;   // joins the scan under way, whose channels may differ
    gScanCursor = 0;
    if (nameLength > 32) nameLength = 0;
    if (const int result = nw_wifi_scan_frequencies(nameLength ? name : nullptr, nameLength, frequencies ? mhz : nullptr, frequencies)) {
        if (!merged) __atomic_store_n(&gScanning, 0u, __ATOMIC_RELEASE);     // the scan under way goes on
        NLOG("the radio refused a scan: %d", result);
        return ENETDOWN;
    }
    if (!merged) {
        sheng_wifi_air_mark(&gAir, mhz, frequencies, now);
        __atomic_store_n(&gScanSinceMs, now, __ATOMIC_RELEASE);
    }
    baldur_wifi_wake();
    return 0;
}

int associate(const Request &rq)
{
    struct Secrets {
        union {
            JoinRequest now;
            OldJoinRequest old;
        } wire;
        JoinNetwork network;
        char pass[65];
        ~Secrets() { wipe(this, sizeof *this); }
    } s;
    memset(&s, 0, sizeof s);
    const bool newer = rq.length == sizeof(JoinRequest);
    if (!newer && rq.length != sizeof(OldJoinRequest)) {
        NWARN("a join request of %u bytes is not understood", rq.length);
        return EINVAL;
    }
    if (copyIn(rq, &s.wire, sizeof s.wire)) return EFAULT;
    if ((newer ? s.wire.now.version : s.wire.old.version) != 1) return EINVAL;
    s.network = newer ? s.wire.now.network : s.wire.old.network;
    const JoinNetwork &network = s.network;
    if (!network.nameLength || network.nameLength > 32 || network.keyLength > 64) return EINVAL;
    // Open networks, passphrases (cipher 10) and a derived 32-byte key (cipher 6); anything else is refused, not guessed.
    unsigned keyLength = network.keyLength;
    if (keyLength == 32 && network.keyCipher == 6) {
        static const char digits[] = "0123456789abcdef";
        for (unsigned i = 0; i < 32; ++i) {
            s.pass[2 * i] = digits[network.key[i] >> 4];
            s.pass[2 * i + 1] = digits[network.key[i] & 15];
        }
        keyLength = 64;
    } else if (keyLength >= 8 && keyLength <= 63 && network.keyCipher == 10) {
        memcpy(s.pass, network.key, keyLength);
    } else if (keyLength) {
        NWARN("a join with a key of kind %u, %u bytes, is not supported", network.keyCipher, keyLength);
        return EINVAL;
    }
    if (!gPower) return ENETDOWN;
    if (!usable()) return __atomic_load_n(&gRadio, __ATOMIC_ACQUIRE) == RadioNone ? EBUSY : ENETDOWN;
    nw_wifi_status status = {};
    nw_wifi_status_get(&status);
    if (status.state >= NW_STA_AUTH) disconnect();              // also for the same network: every request gets its own verdict on the key
    if (status.state >= NW_STA_AUTH || nw_wifi_teardown_pending())
        if (const int error = waitForDisconnect()) return error;
    if (!gPower || !usable()) return ENETDOWN;

    const uint8_t *bssid = nullptr;
    for (const uint8_t byte : network.bssid)
        if (byte) bssid = network.bssid;
    nw_bss_info chosen = {};
    if (!bssid && choose(network.name, network.nameLength, chosen)) bssid = chosen.bssid;
    gJoinResult = kJoinPending;
    gNewJoinLayout = newer;
    gKeyed = keyLength != 0;
    gLinkHidden = false;
    __atomic_store_n(&gJoinWaits, true, __ATOMIC_RELEASE);
    NLOG("join: name of %u bytes, access point %s, key kind %u of %u bytes, authentication %x/%x", network.nameLength, bssid ? "given" : "any",
         network.keyCipher, network.keyLength, newer ? s.wire.now.authLower : s.wire.old.authLower,
         newer ? s.wire.now.authUpper : s.wire.old.authUpper);
    const int result = nw_wifi_connect(network.name, network.nameLength, bssid, keyLength ? s.pass : nullptr, keyLength);
    if (result) {
        gJoinResult = kJoinFailed;
        __atomic_store_n(&gJoinWaits, false, __ATOMIC_RELEASE);
        NLOG("the radio refused the join: %d", result);
        return EINVAL;
    }
    baldur_wifi_wake();
    return 0;
}

int setRequest(Request &rq, uint8_t *scratch, size_t scratchBytes)
{
    switch (rq.type) {
    case kPower: return setPower(rq);
    case kScan:
    case kScanMultiple: return startScan(rq, scratch, scratchBytes);
    case kAssociate: return associate(rq);
    case kDisassociate:
    case kDeauth:
        NLOG("macOS leaves the network");
        disconnect();
        return 0;
    case kPowerSave: {
        uint32_t words[2] = {};
        if (rq.length >= 4 && rq.data && copyIn(rq, words, sizeof words)) return EFAULT;
        const uint32_t mode = rq.length >= 8 && rq.data ? words[1] : rq.length >= 4 && rq.data ? words[0] : static_cast<uint32_t>(rq.value);
        if (mode > 7) return EINVAL;
        const uint32_t before = __atomic_exchange_n(&gPowerSaveMode, mode, __ATOMIC_ACQ_REL);
        if (mode && !before && usable()) nw_wifi_buffer_pool_trim();
        return 0;
    }
    case kScanCacheClear: memset(&gAir, 0, sizeof gAir); return 0;
    case kLocale:
    case kCountryCode:
    case kAuthType:
    case kCipherKey:
    case kRsnElement:
    case kAbortScan:                                            // a scan under way still runs to its end and reports it
    case kVirtualIfState:
    case kProtocolCleanup: return 0;
    case kVirtualIfCreate: {                                    // {version, address, role}: awdl0 (role 6) is there already
        if (!baldur_wifi_awdl()) return EOPNOTSUPP;
        uint32_t words[4] = {};
        if (rq.length >= sizeof words && copyIn(rq, words, sizeof words)) return EFAULT;
        return (rq.length >= sizeof words ? words[3] : static_cast<uint32_t>(rq.value)) == 6 ? 0 : EOPNOTSUPP;
    }
    case kVirtualIfDelete:
    case kGatewayAddress: return baldur_wifi_awdl() ? 0 : EOPNOTSUPP;
    default: return EOPNOTSUPP;
    }
}

// ---- Apple80211: gets ----
union Answer {
    uint8_t raw[10240];
    uint32_t words[16];
    ChannelList channels;
    ChannelsInfo info;
    sheng_wifi_scan_result network;
};

int getRequest(Request &rq, Answer &out)
{
    nw_wifi_status status;
    visibleStatus(status);
    uint32_t *const w = out.words;
    const bool joined = status.state == NW_STA_UP;
    switch (rq.type) {
    case kPower: {
        const uint32_t radio = __atomic_load_n(&gRadio, __ATOMIC_ACQUIRE);
        w[0] = 1;
        w[1] = 1;
        w[2] = gPower && (radio == RadioNone || (usable() && status.state != NW_STA_OFF));
        return copyOut(rq, w, 24);
    }
    case kState: {
        static const uint8_t state[] = {0, 0, 1, 2, 3, 3, 4};   // NW_STA_OFF ... NW_STA_UP as init, scan, authenticate, associate, run
        return answerValue(rq, gPower && status.state < sizeof state ? state[status.state] : 0u);
    }
    case kOpMode: return answerValue(rq, 1);                    // station
    case kAuthType:                                             // {version, open system, WPA2 personal or none, 0}
        w[0] = 1;
        w[1] = 1;
        w[2] = gKeyed ? 0x10 : 0;
        return copyOut(rq, w, 16);
    case kPowerSave: return answerValue(rq, __atomic_load_n(&gPowerSaveMode, __ATOMIC_ACQUIRE));
    case kCardCaps:                                             // 27.3 asks for 23 bytes; the rest is zero
        sheng_wifi_caps_fill(out.raw);
        if (baldur_wifi_awdl()) {
            out.raw[4] |= 0x01;                                 // bit 32: AWDL
            out.raw[9] &= static_cast<uint8_t>(~0x01);          // bit 72: its successor NAN, which nobody here speaks
        }
        return answerBytes(rq, out.raw, 23);
    case kPhyMode:                                              // the core does not say more than the band: 11a or 11g
        w[0] = 1;
        w[1] = 0x01 | 0x02 | 0x04 | 0x08 | 0x10 | 0x80 | 0x100 | 0x200;   // auto, a, b, g, n, ac, ax, be
        w[2] = joined ? (status.freq_mhz >= 4900 ? 0x02 : 0x08) : 0;
        return copyOut(rq, w, 12);
    case kSsid: return status.state < NW_STA_ASSOC || status.ssid_len > 32 ? ENOENT : answerBytes(rq, status.ssid, status.ssid_len);
    case kBssid: return status.state < NW_STA_ASSOC ? ENOENT : answerBytes(rq, status.bssid, sizeof status.bssid);
    case kChannel: {
        if (status.state < NW_STA_AUTH) return ENOENT;
        struct {
            uint32_t version;
            sheng_wifi_channel channel;
        } now = {1, {}};
        fillChannel(now.channel, status.freq_mhz);
        return copyOut(rq, &now, sizeof now);
    }
    case kRssi:
    case kNoise:                                                // {version, radios, unit dBm, per chain[4], together, extension[4], together}
        if (rq.type == kRssi && !joined) return ENOENT;
        w[0] = 1;
        w[1] = 1;
        for (unsigned i = 3; i < 13; ++i) w[i] = static_cast<uint32_t>(rq.type == kRssi ? static_cast<int32_t>(status.signal_dbm) : -95);
        return copyOut(rq, w, 13 * 4);
    case kRate: return answerValue(rq, joined ? status.tx_rate_100kbps / 10 : 0);
    case kTxPower: return answerValue(rq, 15);
    case kLocale: return answerValue(rq, 1);
    case kDriverVersion:
    case kHardwareVersion:
        strlcpy(reinterpret_cast<char *>(out.raw), rq.type == kDriverVersion ? "baldur wifi 1 (ath12k)" : "WCN7860", 256);
        return copyOut(rq, out.raw, 256);
    case kCountryCode: {
        char code[3];
        country(code);
        return answerBytes(rq, code, sizeof code);
    }
    case kAssociateResult: return answerValue(rq, static_cast<uint32_t>(gJoinResult));
    case kConnectionId: {
        const uint32_t connection = joined ? gConnection : 0;
        if (rq.length && rq.data) return copyOut(rq, &connection, sizeof connection);
        rq.value = static_cast<int32_t>(connection);
        return 0;
    }
    case kDeviceTypeInDhcp:
        if (rq.length && rq.data) return copyOut(rq, w, 4);     // no
        rq.value = 0;
        return 0;
    case kSupportedChannels:
    case kHardwareChannels: {
        uint32_t mhz[kChannelMax];
        const unsigned count = collectChannels(mhz);
        out.channels.version = 1;
        out.channels.count = count;
        for (unsigned i = 0; i < count; ++i) {
            fillChannel(out.channels.list[i], mhz[i]);
            out.channels.list[i].flags |= radarChannel(mhz[i]) ? kChannelRadar : kChannelActive;
        }
        return copyOut(rq, &out.channels, sizeof out.channels);
    }
    case kChannelsInfo: {
        uint32_t mhz[kChannelMax];
        const unsigned count = collectChannels(mhz);
        out.info.count = static_cast<uint16_t>(count);
        for (unsigned i = 0; i < count; ++i) {
            sheng_wifi_channel channel = {};
            fillChannel(channel, mhz[i]);
            const bool radar = radarChannel(mhz[i]), wide = mhz[i] >= 5000 && mhz[i] != 5825;
            out.info.number[i] = static_cast<uint8_t>(channel.channel);
            out.info.dfs[i] = out.info.passive[i] = radar;
            out.info.wide40[i] = out.info.wide80[i] = wide;
            out.info.flags[i] = channel.flags | (radar ? kChannelRadar : kChannelActive);
        }
        return copyOut(rq, &out.info, sizeof out.info);
    }
    case kScanResult: {                                         // the next network; EIO after the last. One not heard for a minute is left out
        nw_bss_info network = {};
        uint64_t now;                                           // before the age is taken, so that a network heard before the scan never counts
        do {
            now = bootMs();
            if (!networkHeld(static_cast<int>(gScanCursor), network)) {
                gScanCursor = 0;
                scanListRead();
                return EIO;
            }
            ++gScanCursor;
        } while (sheng_wifi_held_stale(network.age_ms));
        const uint64_t since = __atomic_load_n(&gScanSinceMs, __ATOMIC_ACQUIRE);
        fillResult(out.network, network, rq.length);
        if (gResultsLogged < 12) {
            ++gResultsLogged;
            NLOG("network %u handed to macOS: %u MHz, %d dBm", gScanCursor, network.freq_mhz, network.signal_dbm);
        }
        const int result = copyOut(rq, &out.network, sizeof out.network);
        if (!result && since && now >= since && network.age_ms <= now - since) __atomic_store_n(&gScanHeard, since, __ATOMIC_RELEASE);
        return result;
    }
    case kCurrentNetwork: {
        if (status.state < NW_STA_ASSOC) return ENOENT;
        for (int i = 0, held = networksHeld(); i < held; ++i) {
            nw_bss_info network = {};
            if (!networkHeld(i, network) || memcmp(network.bssid, status.bssid, sizeof status.bssid)) continue;
            network.signal_dbm = status.signal_dbm;
            fillResult(out.network, network, rq.length);
            return copyOut(rq, &out.network, sizeof out.network);
        }
        return ENOENT;
    }
    default: return EOPNOTSUPP;
    }
}

int answer(bool set, Request &rq)
{
    Answer *scratch = static_cast<Answer *>(IOMallocZeroData(sizeof(Answer)));   // too large for the stack
    if (!scratch) return ENOMEM;
    const int error = set ? setRequest(rq, scratch->raw, sizeof scratch->raw) : getRequest(rq, *scratch);
    IOFreeData(scratch, sizeof(Answer));
    return error;
}

// Who asks for what, and the answer: the first sixty, then the first of each type, and joins (a poll that repeats itself every 2 s only).
void logRequest(const char *way, bool set, int type, uint32_t length, const Request &rq, int error)
{
    static uint32_t seen[512 / 32], shown;
    const bool first = type >= 0 && type < 512 && !(seen[type / 32] & 1u << type % 32);
    if (first) seen[type / 32] |= 1u << type % 32;
    if (type == kAssociate || type == kAssociateResult || type == kState || type == kDisassociate) {
        static uint64_t last, lastMs;
        const uint64_t same = static_cast<uint64_t>(type) | static_cast<uint64_t>(set) << 16 | static_cast<uint64_t>(error & 0xff) << 17 |
                              static_cast<uint64_t>(static_cast<uint32_t>(rq.value)) << 32;
        const uint64_t now = bootMs();
        if (same == last && now - lastMs < 2000) return;
        last = same;
        lastMs = now;
    } else if (shown >= 60 && !first) {
        return;
    }
    ++shown;
    char who[24] = "";
    proc_selfname(who, sizeof who);
    NLOG("%s %s %s %d (%u bytes) -> %d (%u bytes, value %d)", who, way, set ? "set" : "get", type, length, error, rq.length, rq.value);
}

int ioctlRequest(unsigned long command, void *data)
{
    Request &rq = *static_cast<Request *>(data);
    rq.kernel = 0;                                              // the caller filled these bytes
    const bool set = command == kSetRequest;
    if (set && !kauth_cred_issuser(kauth_cred_get())) return EPERM;
    const uint32_t length = rq.length;
    const int error = answer(set, rq);
    logRequest("ioctl", set, rq.type, length, rq, error);
    return error;
}

// From the interface's user client: the 40-byte request and its data in a kernel buffer of capacity bytes.
int kernelRequest(unsigned long command, void *request, void *buffer, uint32_t capacity)
{
    if (command != kGetRequest && command != kSetRequest) return EOPNOTSUPP;
    Request rq;
    memcpy(&rq, request, sizeof rq);
    if (rq.length > capacity) rq.length = capacity;
    rq.kernel = 1;
    rq.data = rq.length ? reinterpret_cast<user_addr_t>(buffer) : 0;
    const bool set = command == kSetRequest;
    const uint32_t length = rq.length;
    const int error = answer(set, rq);
    logRequest("client", set, rq.type, length, rq, error);
    memcpy(static_cast<uint8_t *>(request) + offsetof(Request, value), &rq.value, sizeof rq.value);
    memcpy(static_cast<uint8_t *>(request) + offsetof(Request, length), &rq.length, sizeof rq.length);
    return error;
}

// ---- once a second: spare packets, the address, and what moves while joined ----
void logTraffic(ifnet_t en0, unsigned joinedFor)
{
    const char *address = "none";
    ifaddr_t *list = nullptr;
    if (!ifnet_get_address_list_family(en0, &list, AF_INET) && list) {
        sockaddr_in in = {};
        if (list[0] && !ifaddr_address(list[0], reinterpret_cast<sockaddr *>(&in), sizeof in))
            address = (ntohl(in.sin_addr.s_addr) >> 16) == 0xa9fe ? "self-assigned" : "yes";
        ifnet_free_address_list(list);
    }
    ifnet_stats_param stats = {};
    ifnet_stat(en0, &stats);
    NLOG("joined %u s: IPv4 address %s, packets in %llu out %llu; to the stack %u in %u batches (largest %u), refused %u (%d), no buffer %u; "
         "not sent %u", joinedFor, address, stats.packets_in, stats.packets_out, gRxFrames, gRxBatches, gRxLargestBatch, gRxRefused,
         gRxLastError, gRxNoBuffer, gTxRefused);
    NLOG("in: arp %u ip4 %u dhcp %u ip6 %u other %u; out: arp %u ip4 %u dhcp %u ip6 %u other %u; longest %u, chains %u", gKindsIn.arp, gKindsIn.ip4,
         gKindsIn.dhcp, gKindsIn.ip6, gKindsIn.other, gKindsOut.arp, gKindsOut.ip4, gKindsOut.dhcp, gKindsOut.ip6, gKindsOut.other, gRxLongest,
         gRxChains);
    char reasons[160] = "";
    nw_wifi_tx_reasons(reasons, sizeof reasons);
    nw_buffer_stats buffers = {};
    nw_wifi_buffer_stats_get(&buffers);
    NLOG("sent: %s; buffers %llu (most %llu, failed %llu)", reasons, buffers.live_dma, buffers.peak_dma, buffers.allocation_failures);
}

void trafficThread(void *, wait_result_t)
{
    bool addressChecked = false;
    for (unsigned joinedFor = 0;;) {
        IOSleep(1000);
        releaseSpares();
        const ifnet_t en0 = interface();
        if (!en0 || !usable()) continue;
        if (!addressChecked) {
            addressChecked = true;
            uint8_t own[6];
            baldur_wifi_mac(own);
            const bool same = !memcmp(own, gMac, sizeof own);
            const errno_t error = same ? 0 : ifnet_set_lladdr(en0, gMac, sizeof gMac);
            NLOG("en0 exists; its address %s (%d)", same ? "is the radio's" : "was set to the radio's", error);
        }
        nw_wifi_status status = {};
        nw_wifi_status_get(&status);
        if (status.state != NW_STA_UP) {
            joinedFor = 0;
            continue;
        }
        if (status.tx_rate_100kbps) baldur_wifi_ethernet_speed(status.tx_rate_100kbps * 100000ull);
        ++joinedFor;
        if (joinedFor % (joinedFor <= 120 ? 10 : 60) == 0) logTraffic(en0, joinedFor);
        nw_bss_info other = {};
        if (joinedFor == 5 && !gJoinMhz && gRxFrames == gRxAtJoin && gTxFrames - gTxAtJoin >= 3) {
            markDeaf();
            if (choose(status.ssid, status.ssid_len, other)) {
                NLOG("nothing heard from %u MHz for 5 s: leaving for %u MHz", status.freq_mhz, other.freq_mhz);
                disconnect(true, 4);
            }
        }
    }
}

}  // namespace

extern "C" bool baldur_wifi_net_usable(void) { return usable(); }
extern "C" bool baldur_wifi_net_power(void) { return gPower; }
extern "C" void baldur_wifi_net_country(char code[3]) { country(code); }
extern "C" uint32_t baldur_wifi_net_sent(void) { return __atomic_load_n(&gTxFrames, __ATOMIC_RELAXED); }

// The framework opened the interface's request channel (BaldurWifiEther.cpp).
extern "C" void baldur_wifi_net_opened(void)
{
    static uint32_t opened;
    const uint32_t count = __atomic_add_fetch(&opened, 1u, __ATOMIC_RELAXED);
    if (count > 24) return;
    char who[24] = "";
    proc_selfname(who, sizeof who);
    NLOG("%s opened the request channel (%u)", who, count);
}

extern "C" void baldur_wifi_net_attach(void)
{
    if (gAttached) return;
    unsigned sums = 0;
    (void)PE_parse_boot_argn("wifi-hw-csum", &sums, sizeof sums);
    gHardwareSums = sums == 1;
    (void)PE_parse_boot_argn("baldur-wifi-mhz", &gJoinMhz, sizeof gJoinMhz);
    gCachedScan = thread_call_allocate(cachedScanDone, nullptr);
    gAttached = true;
    baldur_wifi_ethernet_attach(transmit, ioctlRequest, kernelRequest);
    NLOG("en0 takes Apple80211 requests; the radio %s; checksums by %s", usable() ? "is there" : "comes later", gHardwareSums ? "the radio" : "macOS");
    if (!usable()) return;
    postDriverAvailable(gPower);
    postEvent(kEvPowerChanged);
}

// Worker thread, once the core reports a station and its address.
extern "C" void baldur_wifi_net_ready(const uint8_t mac[6])
{
    memcpy(gMac, mac, sizeof gMac);
    nw_wifi_set_events(&kEvents);
    gReadyMs = bootMs();
    const uint32_t before = __atomic_exchange_n(&gRadio, static_cast<uint32_t>(RadioReady), __ATOMIC_ACQ_REL);
    nw_wifi_power(gPower);
    static bool started;
    thread_t thread = nullptr;
    if (!started && kernel_thread_start(trafficThread, nullptr, &thread) == KERN_SUCCESS) {
        started = true;
        thread_deallocate(thread);
    }
    baldur_wifi_awdl_radio();
    NLOG("the radio is there%s, power %s%s", before == RadioFailed ? " after all" : "", gPower ? "on" : "off",
         gAttached ? "" : "; en0 is not this driver's: scans only");
    if (!gAttached) return;
    postDriverAvailable(gPower);
    postEvent(kEvPowerChanged);
}

// Worker thread. As a network that was lost (802.11 reason 4, inactivity): macOS looks for it again.
extern "C" void baldur_wifi_net_leave(void) { disconnect(true, 4); }

// Worker thread, before the radio loses its power for a sleep. Until baldur_wifi_net_ready it answers as at the start: switched on, and busy.
extern "C" void baldur_wifi_net_sleep(void)
{
    if (gPower) disconnect(true, 4);
    baldur_wifi_awdl_sleep();
    nw_wifi_power(0);
    __atomic_store_n(&gRadio, static_cast<uint32_t>(RadioNone), __ATOMIC_RELEASE);
}

// Any thread, also before en0 exists.
extern "C" void baldur_wifi_net_failed(void)
{
    if (__atomic_exchange_n(&gRadio, static_cast<uint32_t>(RadioFailed), __ATOMIC_ACQ_REL) == RadioFailed || !gAttached) return;
    postLink(false);
    postDriverAvailable(false);
    postEvent(kEvPowerChanged);
    baldur_wifi_awdl_failed();
}

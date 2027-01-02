// SPDX-License-Identifier: BSD-2-Clause-Patent
// AirDrop's side of the driver: what wifip2pd asks of awdl0 (Apple Wireless Direct Link), and packets between it and the ath12k core, which
// speaks the protocol itself (nw_awdl_*.c: a second station-like device in the firmware that visits the AWDL channels for a few
// milliseconds at a time). From UniXNU-sheng package/WifiAwdl.cpp; UPSTREAM lists the changes. The interface is in BaldurWifiAwdlEther.cpp,
// the requests' layouts and the state behind them are in WifiAwdlCore.h (unchanged from there, tested on the host).
//
// Boot argument baldur-awdl: 0 or absent = nothing of this exists and the core is never told about AWDL; 1 = awdl0. The core does nothing
// for AWDL until macOS asks for it (AirDrop's window, or something nearby announcing itself over Bluetooth), and stops when it is done.
// baldur-awdl-find=0: while AirDrop looks for peers the core keeps the joined network's cadence (visits a second apart; the peers come and
// go); absent or 1: it visits at the transfer cadence then (core/0006), as during a transfer.
//
// Threads. gLock: the state behind the requests; the core's calls and the events are made under it. A thread of macOS that the core has
// stopped for good inside such a call keeps it, so nobody waits for it without a limit (take). gNodeLock: the neighbour table; taken under
// gLock or alone, nothing is called under it. The core's callbacks run on the wireless worker and never take gLock.
//
// Never logged: addresses, names of services, contents of frames.
#include "BaldurWifiInternal.h"
#include <IOKit/IOLib.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOService.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <net/ethernet.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <net/if_types.h>
#include <net/kpi_interface.h>
extern "C" {
#include <net/bpf.h>
}
#include <pexpert/pexpert.h>
#include <string.h>
// core/0006, beyond nw_abi.h: discovery 1 or 0 tells the core whether AirDrop is looking for peers (-1: no change); visits = the core's
// visits of the AWDL channels so far, gone = peers it dropped from its table after the timeout (core/0005). Any thread.
extern "C" void nw_wifi_awdl_presence(int discovery, uint32_t *visits, uint32_t *gone);
#include <sys/errno.h>
#include <sys/kauth.h>
#include <sys/kern_event.h>
#include <sys/kpi_mbuf.h>
#include <sys/proc.h>
#include <sys/socket.h>
#include <sys/systm.h>

#include "nw_abi.h"
#include "WifiAwdlCore.h"

extern "C" {
int baldur_awdl_kev_post(struct kev_msg *) __asm__("_kev_post_msg");    // the header declares it without C linkage
// KERNEL_PRIVATE in <net/kpi_interface.h>; as in bsd/net/kpi_interface.c.
errno_t ifnet_notice_node_presence(ifnet_t, struct sockaddr *, int32_t rssi, int linkQuality, int proximity, u_int8_t services[48]);
errno_t ifnet_notice_node_absence(ifnet_t, struct sockaddr *);
}

#define ALOG(format, ...) baldur_wifi_logf(6, "wifi-awdl: " format, ##__VA_ARGS__)
#define AWARN(format, ...) baldur_wifi_logf(4, "wifi-awdl: " format, ##__VA_ARGS__)

namespace {

constexpr unsigned long kSetRequest = 0x802869c8ul, kGetRequest = 0xc02869c9ul;   // SIOCSA80211, SIOCGA80211
constexpr uint32_t kDataMax = 0x3c00;                           // the framework's largest request
constexpr size_t kFrameMax = 1514;

struct Request {                                                // struct apple80211req
    char interface[16];
    int32_t type, value;
    uint32_t length, reserved;
    user_addr_t data;
};
static_assert(sizeof(Request) == 40 && offsetof(Request, data) == 32, "request layout");
struct DriverEvent {                                            // event 55 as 27.3 reads it (BaldurWifiNet.cpp has the same)
    uint32_t version, flags, available;
    uint8_t unused[0xf8 - 12];
};
static_assert(sizeof(DriverEvent) == 0xf8 && offsetof(DriverEvent, available) == 8, "27.3 driver available event");

IOLock *gLock, *gNodeLock;
sheng_awdl_ioctl_state *gState;                                 // gLock
sheng_awdl_nodes *gNodes;                                       // gNodeLock
bool gThere;                                                    // awdl0 is published
bool gTold;                                                     // the core has our callbacks: the radio came up and has not failed since
uint32_t gSent, gNotSent, gReceived, gNotReceived, gActions, gActionsLost;

template <class T> T now(const T &value) { return __atomic_load_n(&value, __ATOMIC_ACQUIRE); }
void set(bool &flag, bool value) { __atomic_store_n(&flag, value, __ATOMIC_RELEASE); }
uint32_t count(uint32_t &counter) { return __atomic_add_fetch(&counter, 1u, __ATOMIC_RELAXED); }

// The core may be entered at all; and it may be asked to use the radio.
bool coreThere() { return now(gTold) && baldur_wifi_net_usable(); }
bool radioOn() { return coreThere() && baldur_wifi_net_power(); }

bool take()
{
    for (unsigned waited = 0; !IOLockTryLock(gLock); ++waited) {
        if (baldur_wifi_dead() || waited >= 3000) {
            AWARN("a request gives up: the state is held by a thread the core has stopped");
            return false;
        }
        IOSleep(1);
    }
    return true;
}
void leave() { IOLockUnlock(gLock); }

// ---- events: over the socket every event goes through, and over awdl0's event pipe ----
void postEvent(void *, uint32_t code, const void *payload, size_t length)
{
    DriverEvent driver = {};
    if (code == SHENG_A80211_EV_DRIVER_AVAILABLE && payload && length == 4) {
        memcpy(&driver.available, payload, 4);
        payload = &driver;
        length = sizeof driver;
    }
    if (code != SHENG_A80211_EV_AWDL_AF_RX) {                   // frames of other devices only go to privileged readers of the pipe
        char name[16] = "awdl0";
        kev_msg message = {};
        message.vendor_code = KEV_VENDOR_APPLE;
        message.kev_class = 6;
        message.kev_subclass = 1;
        message.event_code = code;
        message.dv[0].data_length = sizeof name;
        message.dv[0].data_ptr = name;
        if (payload && length) {
            message.dv[1].data_length = static_cast<uint32_t>(length);
            message.dv[1].data_ptr = const_cast<void *>(payload);
        }
        if (const int error = baldur_awdl_kev_post(&message)) ALOG("event %u -> %d", code, error);
    }
    baldur_wifi_awdl_event(code, payload, length);
}

// ---- neighbours: awdl0 has no neighbour discovery of its own, a peer becomes reachable when the driver says so ----
bool hasIpv6(ifnet_t awdl0)
{
    ifaddr_t *list = nullptr;
    if (ifnet_get_address_list_family(awdl0, &list, AF_INET6) || !list) return false;
    const bool any = list[0] != nullptr;
    ifnet_free_address_list(list);
    return any;
}

// Without gLock or gNodeLock. What cannot be told yet (awdl0 has no IPv6 address so far) stays in the table for the next time.
void tellNeighbours()
{
    const ifnet_t awdl0 = baldur_wifi_awdl_ifnet();
    if (!awdl0 || !hasIpv6(awdl0)) return;
    sheng_awdl_node_event events[SHENG_AWDL_MAX_NODE_EVENTS];
    IOLockLock(gNodeLock);
    const uint32_t count = sheng_awdl_nodes_take_events(gNodes, events, SHENG_AWDL_MAX_NODE_EVENTS);
    IOLockUnlock(gNodeLock);
    for (uint32_t i = 0; i < count; ++i) {
        // Nearby frames are anybody's: our own address or a group's would point the kernel at a route that is no neighbour's.
        if ((events[i].mac[0] & 1) || !memcmp(events[i].mac, gState->mac, 6)) continue;
        sockaddr_dl address = {};
        address.sdl_len = sizeof address;
        address.sdl_family = AF_LINK;
        address.sdl_index = static_cast<u_short>(ifnet_index(awdl0));
        address.sdl_type = IFT_ETHER;
        address.sdl_alen = 6;
        memcpy(LLADDR(&address), events[i].mac, 6);
        const bool present = events[i].kind == SHENG_AWDL_NODE_PRESENT;
        u_int8_t services[48] = {};
        const errno_t error = present ? ifnet_notice_node_presence(awdl0, reinterpret_cast<sockaddr *>(&address), events[i].rssi, 100, 100, services)
                                      : ifnet_notice_node_absence(awdl0, reinterpret_cast<sockaddr *>(&address));
        ALOG("a peer is %s, %d dBm -> %d", present ? "reachable" : "gone", events[i].rssi, error);
    }
}
void forgetNeighbours()
{
    IOLockLock(gNodeLock);
    sheng_awdl_nodes_clear(gNodes);
    IOLockUnlock(gNodeLock);
    tellNeighbours();
}

// ---- what the state asks for (under gLock). While the radio is off or not there yet it is only remembered: resume() catches up ----
// baldur-awdl-xfer=1 or 2: a faster transfer at the station's cost (core/0003); goes to the core in the high byte of the mode
static uint32_t transferLevel()
{
    static uint32_t level = ~0u;
    if (level == ~0u) {
        unsigned n = 0;
        level = PE_parse_boot_argn("baldur-awdl-xfer", &n, sizeof n) && n <= 2 ? n : 0;
        if (level) ALOG("transfers at level %u", level);
    }
    return level;
}
int configure(void *, int enable, uint32_t mode, const uint8_t *mac)
{
    ALOG("AWDL %s%s", enable ? "on" : "off", radioOn() ? "" : " (the radio is not)");
    mode = (mode & 0xffu) | transferLevel() << 8;
    return enable ? (radioOn() ? nw_wifi_awdl_configure(1, mode, mac) : 0) : coreThere() ? nw_wifi_awdl_configure(0, mode, mac) : 0;
}
int setChannels(void *, const uint16_t *mhz, size_t count) { return coreThere() ? nw_wifi_awdl_set_chanseq(mhz, count) : 0; }
void getStatus(void *, nw_wifi_awdl_status *out)
{
    memset(out, 0, sizeof *out);
    if (coreThere()) nw_wifi_awdl_status_get(out);
}
void getCountry(void *, char code[3]) { baldur_wifi_net_country(code); }
void quiesce(void *)
{
    if (coreThere()) nw_wifi_awdl_sleep_quiesce();
}
void setLink(void *, int up) { baldur_wifi_awdl_link(up != 0); }
void wakeWorker(void *) { baldur_wifi_wake(); }
int sendAction(void *, const uint8_t *to, uint32_t mhz, const uint8_t *body, size_t length)
{
    return radioOn() ? nw_wifi_awdl_tx_action(to, mhz, body, length) : -ENETDOWN;
}
int setServices(void *, const uint8_t *records, size_t length) { return coreThere() ? nw_wifi_awdl_set_service_tlvs(records, length) : 0; }
void peerPosted(void *, const uint8_t mac[6])
{
    IOLockLock(gNodeLock);
    sheng_awdl_nodes_ppp_done(gNodes, mac);
    IOLockUnlock(gNodeLock);
}
// baldur-awdl-find=0: looking for peers leaves the visits as they are
static bool findWanted()
{
    static int wanted = -1;
    if (wanted < 0) {
        unsigned n = 1;
        wanted = !PE_parse_boot_argn("baldur-awdl-find", &n, sizeof n) || n != 0;
        if (!wanted) ALOG("looking for peers at the joined network's cadence");
    }
    return wanted;
}
void setDiscovery(void *, int on)
{
    ALOG("AirDrop is %slooking for peers", on ? "" : "not ");
    if (findWanted() && coreThere()) nw_wifi_awdl_presence(on, nullptr, nullptr);
}
const sheng_awdl_ops kOps = {nullptr, configure, setChannels, getStatus, getCountry, quiesce, postEvent, setLink, wakeWorker, sendAction,
                             setServices, peerPosted, setDiscovery};
const sheng_awdl_errnos kErrors = {EINVAL, EOPNOTSUPP};

// ---- callbacks of the core, on the worker, outside its locks ----
void onPacket(const uint8_t *frame, size_t length)
{
    const ifnet_t awdl0 = baldur_wifi_awdl_ifnet();
    constexpr size_t kAlign = 2;                                // the IP header behind 14 bytes of Ethernet starts on a multiple of 4
    unsigned pieces = 1;
    mbuf_t packet = nullptr;
    if (!awdl0 || !frame || length < 14 || length > kFrameMax || mbuf_allocpacket(MBUF_DONTWAIT, length + kAlign, &pieces, &packet) || !packet) {
        count(gNotReceived);
        return;
    }
    // One cluster holds it; anything else is refused rather than filled wrongly.
    if (mbuf_next(packet) || mbuf_maxlen(packet) < mbuf_leadingspace(packet) + kAlign + length) {
        mbuf_freem(packet);
        count(gNotReceived);
        return;
    }
    uint8_t *data = static_cast<uint8_t *>(mbuf_datastart(packet)) + mbuf_leadingspace(packet) + kAlign;
    if (mbuf_setdata(packet, data, length)) {
        mbuf_freem(packet);
        count(gNotReceived);
        return;
    }
    memcpy(data, frame, length);
    mbuf_pkthdr_setlen(packet, length);
    mbuf_pkthdr_setrcvif(packet, awdl0);
    bpf_tap_in(awdl0, DLT_EN10MB, packet, nullptr, 0);
    mbuf_pkthdr_setheader(packet, data);
    mbuf_adj(packet, ETHER_HDR_LEN);
    if (ifnet_input(awdl0, packet, nullptr)) {                  // it has freed the packet
        count(gNotReceived);
        return;
    }
    ifnet_stat_increment_in(awdl0, 1, static_cast<uint32_t>(length), 0);
    count(gReceived);
}

void onState(const nw_wifi_awdl_status *status)
{
    static uint32_t told;                                       // the worker's alone
    if (told < 200) {
        ++told;
        uint32_t visits = 0, gone = 0;                          // the core's: visits of the AWDL channels, peers dropped after the timeout
        if (coreThere()) nw_wifi_awdl_presence(-1, &visits, &gone);
        ALOG("%s, %s, peers %u; announcements out %u in %u; packets out %u (radio %u, not sent %u), in %u (radio %u, lost %u); "
             "frames to macOS %u, lost %u; gone %u visits %u", status->enabled ? "on" : "off", status->is_master ? "leading" : "following",
             status->peer_count, status->tx_psf + status->tx_mif, status->rx_psf + status->rx_mif, now(gSent), status->tx_data, now(gNotSent),
             now(gReceived), status->rx_data, now(gNotReceived), now(gActions), now(gActionsLost), gone, visits);
    }
    static uint32_t posted = ~0u;                               // the worker's alone
    const uint32_t state = status->enabled ? (status->is_master ? 2u : 1u) : 0u;
    if (state != posted) {                                      // the core also sends its state every 30 s, for the line: no news for macOS
        posted = state;
        postEvent(nullptr, SHENG_A80211_EV_AWDL_SYNC_STATE, &state, sizeof state);
    }
    IOLockLock(gNodeLock);
    sheng_awdl_nodes_update(gNodes, status);
    IOLockUnlock(gNodeLock);
    tellNeighbours();
}

// A frame of a device nearby, for wifip2pd, which keeps the list of peers.
void onAction(const nw_wifi_awdl_action_meta *meta, const uint8_t *body, size_t length)
{
    const size_t size = SHENG_AWDL_ACT_FRM_HDR_BYTES + length;
    uint8_t *event = length >= 16 && length <= SHENG_AWDL_AF_RX_MAX_BODY ? static_cast<uint8_t *>(IOMallocData(size)) : nullptr;
    size_t used = 0;
    if (event && sheng_awdl_build_af_rx_event(meta, body, length, event, size, &used)) {
        postEvent(nullptr, SHENG_A80211_EV_AWDL_AF_RX, event, used);
        count(gActions);
    } else {
        count(gActionsLost);
    }
    if (event) IOFreeData(event, size);
}

const nw_wifi_awdl_events kEvents = {onPacket, onState, nullptr, onAction};   // Bluetooth keeps to its own 2.4 GHz scheme: nobody to tell

// ---- the radio comes and goes (under gLock) ----
// Also after it was away: the core is told again what macOS wants now.
void resume()
{
    if (!now(gTold)) {
        nw_wifi_awdl_set_events(&kEvents);
        set(gTold, true);
    }
    if (gState->custom_chanseq || gState->country_explicit) {
        uint16_t mhz[16];
        for (unsigned i = 0; i < 16; ++i) mhz[i] = gState->chanseq[i] ? sheng_awdl_chan_to_freq_mhz(gState->chanseq[i]) : 0;
        (void)setChannels(nullptr, mhz, 16);
    }
    gState->sync_enabled = 0;
    gState->discovery_on = 0;
    sheng_awdl_handle_radio_power(gState, &kOps, 1);
}

// ---- requests ----
bool worthTelling(int type)
{
    switch (type) {
    case SHENG_A80211_AWDL_SYNC_ENABLED:
    case SHENG_A80211_AWDL_SERVICE_PARAMS:
    case SHENG_A80211_AWDL_PEER_SVC_REQ:
    case SHENG_A80211_AWDL_OOB_REQ:
    case SHENG_A80211_AWDL_PEER_TRAFFIC:
    case SHENG_A80211_AWDL_OPER_MODE:
    case SHENG_A80211_AWDL_OOB_AUTO_REQ:
    case SHENG_A80211_AWDL_ADVERTISERS: return true;
    default: return false;
    }
}

void logRequest(const char *way, bool set, int type, uint32_t length, int value, int error)
{
    static uint32_t seen[1024 / 32], told;
    const uint32_t bit = 1u << (static_cast<unsigned>(type) % 32);
    const bool first = type >= 0 && type < 1024 && !(__atomic_fetch_or(&seen[type / 32], bit, __ATOMIC_RELAXED) & bit);
    const bool wanted = (set && worthTelling(type)) || (error && error != EOPNOTSUPP);
    if (!first && (!wanted || now(told) >= 120)) return;
    count(told);
    char who[24] = "";
    proc_selfname(who, sizeof who);
    ALOG("%s %s %s %d (%u bytes) -> %d (value %d)", who, way, set ? "set" : "get", type, length, error, value);
}

// data: length bytes of kernel memory, or null. *answered: how many of them (at most length) are the answer of a get.
int answer(const char *way, bool set, Request &rq, uint8_t *data, uint32_t length, uint32_t *answered)
{
    int32_t value = rq.value;
    uint32_t used = length;
    if (!take()) return ENXIO;
    const int error = sheng_awdl_handle_ioctl(gState, &kOps, &kErrors, set, rq.type, &value, &used, data, length);
    leave();
    if (set && !error && rq.type == SHENG_A80211_AWDL_PEER_PRESENCE) tellNeighbours();
    if (!error && !set) rq.value = value;
    *answered = used < length ? used : length;
    logRequest(way, set, rq.type, length, value, error);
    return error;
}

IOReturn powerChange(void *, void *, natural_t message, IOService *, void *, vm_size_t)
{
    const bool sleeps = message == kIOMessageSystemWillSleep;
    if (!sleeps && message != kIOMessageSystemHasPoweredOn && message != kIOMessageSystemWillNotSleep) return kIOReturnSuccess;
    if (!take()) return kIOReturnSuccess;
    if (sleeps) sheng_awdl_handle_sleep(gState, &kOps);
    else if (gState->sleeping) sheng_awdl_handle_wake(gState, &kOps);
    leave();
    if (sleeps) forgetNeighbours();
    return kIOReturnSuccess;
}

}  // namespace

// ---- from awdl0 (BaldurWifiAwdlEther.cpp) ----
extern "C" void baldur_wifi_awdl_opened(void)
{
    static uint32_t opened;
    if (__atomic_add_fetch(&opened, 1u, __ATOMIC_RELAXED) > 24) return;
    char who[24] = "";
    proc_selfname(who, sizeof who);
    ALOG("%s opened awdl0's request channel", who);
}

extern "C" void baldur_wifi_awdl_enabled(bool on)
{
    ALOG("macOS switches awdl0 %s", on ? "on" : "off");
    if (!take()) return;
    if (!on) sheng_awdl_handle_radio_power(gState, &kOps, 0);
    else if (radioOn()) resume();
    else if (baldur_wifi_net_power()) sheng_awdl_handle_radio_power(gState, &kOps, 1);   // the radio comes later
    leave();
    if (!on) forgetNeighbours();
}

extern "C" int baldur_wifi_awdl_output(mbuf_t packet)
{
    const ifnet_t awdl0 = baldur_wifi_awdl_ifnet();
    const size_t length = mbuf_pkthdr_len(packet);
    int error = EINVAL;
    if (length >= 14 && length <= kFrameMax) {
        uint8_t *frame = radioOn() ? static_cast<uint8_t *>(IOMallocData(length)) : nullptr;
        error = frame ? mbuf_copydata(packet, 0, length, frame) : radioOn() ? ENOMEM : ENETDOWN;
        if (!error) {
            const int result = nw_wifi_awdl_tx(frame, length);  // it copies; Linux numbers
            error = !result ? 0 : result == -22 ? EINVAL : ENOBUFS;
        }
        if (frame) IOFreeData(frame, length);
    }
    mbuf_freem(packet);
    if (!error) baldur_wifi_wake();
    count(error ? gNotSent : gSent);
    if (awdl0) ifnet_stat_increment_out(awdl0, error ? 0 : 1, error ? 0 : static_cast<uint32_t>(length), error ? 1 : 0);
    return error;
}

// The interface's ioctl: the request in kernel memory, its data at the caller.
extern "C" int baldur_wifi_awdl_ioctl(unsigned long command, void *request)
{
    Request &rq = *static_cast<Request *>(request);
    const bool set = command == kSetRequest;
    if (set && !kauth_cred_issuser(kauth_cred_get())) return EPERM;
    const uint32_t length = !rq.data ? 0 : rq.length < kDataMax ? rq.length : kDataMax;
    uint8_t *data = length ? static_cast<uint8_t *>(IOMallocZeroData(length)) : nullptr;
    if (length && !data) return ENOMEM;
    uint32_t answered = 0;
    int error = set && length ? copyin(rq.data, data, length) : 0;
    if (!error) error = answer("ioctl", set, rq, data, length, &answered);
    if (!error && !set) {
        rq.length = answered;
        if (answered) error = copyout(data, rq.data, answered);
    }
    if (data) IOFreeData(data, length);
    return error;
}

// From the request channel: both in kernel memory, data has capacity bytes.
extern "C" int baldur_wifi_awdl_request(unsigned long command, void *request, void *data, uint32_t capacity)
{
    if (command != kGetRequest && command != kSetRequest) return EOPNOTSUPP;
    Request rq;
    memcpy(&rq, request, sizeof rq);
    const uint32_t length = rq.length < capacity ? rq.length : capacity;
    uint32_t answered = 0;
    const int error = answer("client", command == kSetRequest, rq, length ? static_cast<uint8_t *>(data) : nullptr, length, &answered);
    memcpy(static_cast<uint8_t *>(request) + offsetof(Request, value), &rq.value, sizeof rq.value);
    memcpy(static_cast<uint8_t *>(request) + offsetof(Request, length), &answered, sizeof answered);
    return error;
}

// ---- from the rest of the driver ----
extern "C" bool baldur_wifi_awdl(void) { return now(gThere); }

extern "C" void baldur_wifi_awdl_start(void)
{
    unsigned level = 0;
    if (gState || !PE_parse_boot_argn("baldur-awdl", &level, sizeof level) || level != 1) return;
    gLock = IOLockAlloc();
    gNodeLock = IOLockAlloc();
    gNodes = static_cast<sheng_awdl_nodes *>(IOMallocZeroData(sizeof *gNodes));
    auto *state = static_cast<sheng_awdl_ioctl_state *>(IOMallocZeroData(sizeof *gState));
    const char *failed = gLock && gNodeLock && gNodes && state ? nullptr : "memory";
    uint8_t mac[6];
    baldur_wifi_mac(mac);
    if (!failed) {
        sheng_awdl_nodes_init(gNodes);
        sheng_awdl_state_init(state, mac);                      // awdl0's address: made from en0's, as macOS does it
        gState = state;
        failed = baldur_wifi_awdl_publish(state->mac);
    }
    if (failed) {                                               // the little memory stays: a half-made awdl0 may still call in
        AWARN("awdl0 failed at: %s; no AirDrop, Wi-Fi is not affected", failed);
        return;
    }
    set(gThere, true);
    ALOG("awdl0 is there; the radio %s", baldur_wifi_net_usable() ? "too" : "comes later");
    (void)registerSleepWakeInterest(powerChange, nullptr, nullptr);
    if (baldur_wifi_net_usable()) baldur_wifi_awdl_radio();
}

// The radio came up, or macOS switched it. Any thread; the worker's callbacks and gLock's other holders never wait for each other.
extern "C" void baldur_wifi_awdl_sleep(void)
{
    if (!now(gThere) || !take()) return;
    sheng_awdl_handle_radio_power(gState, &kOps, 0);            // the core is told to stop as well (quiesce)
    leave();
    forgetNeighbours();
}
extern "C" void baldur_wifi_awdl_radio(void)
{
    if (!baldur_wifi_net_power()) return baldur_wifi_awdl_sleep();
    if (!now(gThere) || !take()) return;
    if (baldur_wifi_net_usable()) resume();
    leave();
}

// Any thread, also one the core has just stopped and that holds gLock: nothing here takes it.
extern "C" void baldur_wifi_awdl_failed(void)
{
    if (!now(gThere)) return;
    set(gTold, false);
    baldur_wifi_awdl_link(false);
    const uint32_t available = 0;
    postEvent(nullptr, SHENG_A80211_EV_POWER_CHANGED, nullptr, 0);
    postEvent(nullptr, SHENG_A80211_EV_DRIVER_AVAILABLE, &available, sizeof available);
    forgetNeighbours();
}

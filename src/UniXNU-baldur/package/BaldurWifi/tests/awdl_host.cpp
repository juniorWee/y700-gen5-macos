// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of BaldurWifiAwdl.cpp against a fake kernel and a fake ath12k core: nothing happens without the boot argument; what macOS asks
// before the radio is there reaches the core afterwards; radio off and on; a radio that fails; a thread the core never gives back; packets
// both ways, each freed exactly once; neighbours; the limits of a request; and all of it at once from several threads.
#include "fake_kernel.h"
#include "BaldurWifiInternal.h"
#include "nw_abi.h"
#include "WifiAwdlCore.h"
#include <atomic>
#include <chrono>
#include <functional>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "awdl_host.cpp:%d: %s\n", __LINE__, #c); abort(); } } while (0)
struct IOLock { std::timed_mutex m; };
struct FakeIfnet { int unused; };
struct FakeAddress { int unused; };
struct FakeMbuf { std::vector<uint8_t> room; size_t at = 0, held = 0, packet = 0; void *header = nullptr; ifnet_t from = nullptr; };

constexpr unsigned long kSet = 0x802869c8ul, kGet = 0xc02869c9ul;
static FakeIfnet gAwdl0;
static std::atomic<int> gBootArg{-1}, gAllocated{0}, gPackets{0}, gInput{0}, gTap{0}, gPublished{0}, gSuper{1}, gInputFails{0};
static std::atomic<bool> gUsable{false}, gPower{true}, gDead{false}, gNamed{true}, gAddressed{true}, gLink{false}, gHang{false}, gHanging{false};
static std::atomic<int> gSetEvents{0}, gOn{0}, gOff{0}, gQuiesced{0}, gTx{0}, gStatus{0}, gChannels{0}, gTxAnswer{0}, gEnteredDead{0};
static std::atomic<int> gKernelEvents{0}, gPipeEvents{0}, gFrames{0}, gLogs{0};
static std::atomic<uint32_t> gLastAvailable{99};
static nw_wifi_awdl_events gEvents;
static std::atomic<int> gDiscovery{-1}, gFind{-1}, gPresenceReads{0};   // what the core was told last: AirDrop looks for peers; the boot word
static std::mutex gTable;
static std::set<std::vector<uint8_t>> gNeighbours;
static IOServiceInterestHandler gSleepHandler;
static const char *gPublishAnswer;

// ---- kernel ----
IOLock *IOLockAlloc() { return new IOLock; }
void IOLockLock(IOLock *l) { l->m.lock(); }
void IOLockUnlock(IOLock *l) { l->m.unlock(); }
bool IOLockTryLock(IOLock *l) { return l->m.try_lock(); }
void IOSleep(unsigned ms) { std::this_thread::sleep_for(std::chrono::microseconds(ms * 20)); }
void *IOMallocData(size_t n) { ++gAllocated; return malloc(n); }
void *IOMallocZeroData(size_t n) { ++gAllocated; return calloc(1, n); }
void IOFreeData(void *p, size_t) { CHECK(p); --gAllocated; free(p); }
int PE_parse_boot_argn(const char *name, void *out, int size)
{
    if (!strcmp(name, "baldur-awdl-xfer")) return 0;             // the transfer level: not given here
    if (!strcmp(name, "baldur-awdl-find")) {                     // looking for peers changes the visits, unless 0
        if (gFind < 0) return 0;
        const unsigned value = static_cast<unsigned>(gFind.load());
        memcpy(out, &value, 4);
        return 1;
    }
    CHECK(!strcmp(name, "baldur-awdl") && size == 4);
    if (gBootArg < 0) return 0;
    const unsigned value = static_cast<unsigned>(gBootArg.load());
    memcpy(out, &value, 4);
    return 1;
}
IONotifier *registerSleepWakeInterest(IOServiceInterestHandler handler, void *, void *) { gSleepHandler = handler; return nullptr; }
void proc_selfname(char *out, int size) { snprintf(out, static_cast<size_t>(size), "test"); }
fk_cred_t kauth_cred_get() { return nullptr; }
int kauth_cred_issuser(fk_cred_t) { return gSuper; }
int copyin(user_addr_t from, void *to, size_t n) { if (from == 1) return EFAULT; memcpy(to, reinterpret_cast<void *>(from), n); return 0; }
int copyout(const void *from, user_addr_t to, size_t n) { if (to == 1) return EFAULT; memcpy(reinterpret_cast<void *>(to), from, n); return 0; }
errno_t ifnet_get_address_list_family(ifnet_t, ifaddr_t **out, sa_family_t family)
{
    CHECK(family == AF_INET6);
    static FakeAddress address;
    *out = new ifaddr_t[2]{gAddressed ? &address : nullptr, nullptr};
    return 0;
}
void ifnet_free_address_list(ifaddr_t *list) { delete[] list; }
u_int32_t ifnet_index(ifnet_t) { return 9; }
errno_t ifnet_input(ifnet_t to, mbuf_t m, const void *)
{
    CHECK(to == &gAwdl0 && m->from == to && m->header && m->packet == m->held && m->at % 4 == 0);
    delete m;
    --gPackets;
    if (gInputFails) return ENOBUFS;
    ++gInput;
    return 0;
}
errno_t ifnet_stat_increment_in(ifnet_t, u_int32_t, u_int32_t, u_int32_t) { return 0; }
errno_t ifnet_stat_increment_out(ifnet_t, u_int32_t, u_int32_t, u_int32_t) { return 0; }
extern "C" void bpf_tap_in(ifnet_t, u_int32_t, mbuf_t m, void *, size_t) { CHECK(m->packet == m->held); ++gTap; }
errno_t mbuf_allocpacket(int, size_t n, unsigned *pieces, mbuf_t *out)
{
    CHECK(pieces && *pieces == 1 && n <= 2048);
    *out = new FakeMbuf;
    (*out)->room.resize(2048);
    ++gPackets;
    return 0;
}
mbuf_t mbuf_next(mbuf_t) { return nullptr; }
size_t mbuf_maxlen(mbuf_t m) { return m->room.size(); }
size_t mbuf_leadingspace(mbuf_t m) { return m->at; }
void *mbuf_datastart(mbuf_t m) { return m->room.data(); }
errno_t mbuf_setdata(mbuf_t m, void *data, size_t n)
{
    m->at = static_cast<size_t>(static_cast<uint8_t *>(data) - m->room.data());
    m->held = n;
    CHECK(m->at + n <= m->room.size());
    return 0;
}
void mbuf_pkthdr_setlen(mbuf_t m, size_t n) { m->packet = n; }
size_t mbuf_pkthdr_len(mbuf_t m) { return m->packet; }
void mbuf_pkthdr_setrcvif(mbuf_t m, ifnet_t i) { m->from = i; }
void mbuf_pkthdr_setheader(mbuf_t m, void *h) { m->header = h; }
void mbuf_adj(mbuf_t m, int n) { m->at += static_cast<size_t>(n); m->held -= static_cast<size_t>(n); m->packet -= static_cast<size_t>(n); }
void mbuf_freem(mbuf_t m) { delete m; --gPackets; }
errno_t mbuf_copydata(mbuf_t m, size_t from, size_t n, void *to) { CHECK(from + n <= m->held); memcpy(to, m->room.data() + m->at + from, n); return 0; }

extern "C" {
int fakeKevPost(kev_msg *m) __asm__("_kev_post_msg");
int fakeKevPost(kev_msg *m)
{
    CHECK(m->vendor_code == 1 && m->kev_class == 6 && m->kev_subclass == 1 && !strcmp(static_cast<char *>(m->dv[0].data_ptr), "awdl0"));
    CHECK(m->event_code != SHENG_A80211_EV_AWDL_AF_RX);         // frames of others never go to the public socket
    if (m->event_code == SHENG_A80211_EV_DRIVER_AVAILABLE) {
        CHECK(m->dv[1].data_length == 0xf8);
        uint32_t available;
        memcpy(&available, static_cast<uint8_t *>(m->dv[1].data_ptr) + 8, 4);
        gLastAvailable = available;
    }
    ++gKernelEvents;
    return 0;
}
errno_t ifnet_notice_node_presence(ifnet_t, sockaddr *sa, int32_t, int, int, u_int8_t[48]);
errno_t ifnet_notice_node_absence(ifnet_t, sockaddr *);
static std::vector<uint8_t> nodeOf(sockaddr *sa)
{
    auto *s = reinterpret_cast<sockaddr_dl *>(sa);
    CHECK(s->sdl_family == AF_LINK && s->sdl_alen == 6 && s->sdl_len == sizeof *s && s->sdl_nlen == 0 && s->sdl_index == 9 && gAddressed);
    const auto *mac = reinterpret_cast<uint8_t *>(LLADDR(s));
    return {mac, mac + 6};
}
errno_t ifnet_notice_node_presence(ifnet_t, sockaddr *sa, int32_t, int, int, u_int8_t[48])
{
    std::lock_guard<std::mutex> hold(gTable);
    gNeighbours.insert(nodeOf(sa));
    return 0;
}
errno_t ifnet_notice_node_absence(ifnet_t, sockaddr *sa)
{
    std::lock_guard<std::mutex> hold(gTable);
    gNeighbours.erase(nodeOf(sa));
    return 0;
}

// ---- rest of the driver ----
void baldur_wifi_logf(int, const char *format, ...)
{
    char line[600];
    va_list args;
    va_start(args, format);
    vsnprintf(line, sizeof line, format, args);
    va_end(args);
    ++gLogs;
    if (getenv("AWDL_HOST_LOG")) puts(line);
}
void baldur_wifi_wake(void) {}
bool baldur_wifi_dead(void) { return gDead; }
void baldur_wifi_mac(uint8_t mac[6]) { const uint8_t own[6] = {0x02, 0x11, 0x22, 0x33, 0x44, 0x55}; memcpy(mac, own, 6); }
bool baldur_wifi_net_usable(void) { return gUsable && !gDead; }
bool baldur_wifi_net_power(void) { return gPower; }
void baldur_wifi_net_country(char code[3]) { memcpy(code, "CN", 3); }
const char *baldur_wifi_awdl_publish(const uint8_t mac[6]) { CHECK(!(mac[0] & 1) && (mac[0] & 2)); ++gPublished; return gPublishAnswer; }
void baldur_wifi_awdl_link(bool up) { gLink = up; }
ifnet_t baldur_wifi_awdl_ifnet(void) { return gPublished && gNamed ? &gAwdl0 : nullptr; }
void baldur_wifi_awdl_event(uint32_t code, const void *payload, size_t length)
{
    volatile uint8_t sum = 0;
    for (size_t i = 0; i < length; ++i) sum = static_cast<uint8_t>(sum + static_cast<const uint8_t *>(payload)[i]);
    if (code == SHENG_A80211_EV_AWDL_AF_RX) ++gFrames;
    ++gPipeEvents;
}

// ---- the core: nobody may enter it before it runs, after it died, or for the radio while that is off ----
static void entered()
{
    if (!gUsable) ++gEnteredDead;
}
void nw_wifi_awdl_set_events(const nw_wifi_awdl_events *e) { entered(); gEvents = *e; ++gSetEvents; }
int nw_wifi_awdl_configure(int on, uint32_t, const uint8_t *)
{
    entered();
    if (gHang) {
        gHanging = true;
        for (;;) std::this_thread::sleep_for(std::chrono::hours(1));   // as a thread the core parks for good
    }
    ++(on ? gOn : gOff);
    return 0;
}
int nw_wifi_awdl_tx(const uint8_t *frame, size_t n) { entered(); CHECK(n >= 14 && n <= 1514 && frame[0] == 0x33); ++gTx; return gTxAnswer; }
void nw_wifi_awdl_status_get(nw_wifi_awdl_status *s) { entered(); s->enabled = 1; ++gStatus; }
int nw_wifi_awdl_set_chanseq(const uint16_t *, size_t n) { entered(); CHECK(n <= 16); ++gChannels; return 0; }
void nw_wifi_awdl_sleep_quiesce(void) { entered(); ++gQuiesced; }
int nw_wifi_awdl_tx_action(const uint8_t *, uint32_t, const uint8_t *, size_t) { entered(); return 0; }
int nw_wifi_awdl_set_service_tlvs(const uint8_t *, size_t) { entered(); return 0; }
void nw_wifi_awdl_presence(int discovery, uint32_t *visits, uint32_t *gone)
{
    entered();
    if (discovery >= 0) gDiscovery = discovery;
    else ++gPresenceReads;
    if (visits) *visits = 7;
    if (gone) *gone = 1;
}
}

struct Request { char interface[16]; int32_t type, value; uint32_t length, reserved; user_addr_t data; };
static int client(unsigned long command, int type, void *data, uint32_t length, int value = 0, uint32_t *answered = nullptr, int *valueOut = nullptr)
{
    Request rq = {"awdl0", type, value, length, 0, 0};
    const int error = baldur_wifi_awdl_request(command, &rq, data, length);
    if (answered) *answered = rq.length;
    if (valueOut) *valueOut = rq.value;
    return error;
}
static int sync(bool on) { uint32_t words[3] = {1, 0, on}; return client(kSet, SHENG_A80211_AWDL_SYNC_ENABLED, words, sizeof words); }
static mbuf_t packet(size_t n)
{
    auto *m = new FakeMbuf;
    m->room.assign(n + 2, 0x33);
    m->at = 2;
    m->held = m->packet = n;
    ++gPackets;
    return m;
}
static nw_wifi_awdl_status peers(std::initializer_list<uint8_t> last, uint8_t first = 0x06)
{
    nw_wifi_awdl_status s = {};
    s.enabled = 1;
    for (uint8_t n : last) {
        auto &p = s.peers[s.peer_count++];
        const uint8_t mac[6] = {first, 1, 2, 3, 4, n};
        memcpy(p.mac, mac, 6);
        p.rssi_dbm = -50;
    }
    return s;
}
static void presence(const uint8_t mac[6])                      // wifip2pd has met the peer: request 415
{
    uint8_t data[12] = {};
    memcpy(data + 4, mac, 6);
    CHECK(client(kSet, SHENG_A80211_AWDL_PEER_PRESENCE, data, sizeof data) == (gDead ? ENXIO : 0) || gDead);
}

// Each scenario is a process of its own: the driver's state is made once per start.
static void absent()
{
    for (int level : {-1, 0, 2}) {
        gBootArg = level;
        gUsable = true;
        baldur_wifi_awdl_start();
        baldur_wifi_awdl_radio();
        baldur_wifi_awdl_failed();
        CHECK(!baldur_wifi_awdl() && !gPublished && !gAllocated && !gSetEvents && !gKernelEvents && !gPipeEvents && !gLogs && !gSleepHandler);
    }
}
static void lifetime()
{
    gBootArg = 1;
    baldur_wifi_awdl_start();
    CHECK(baldur_wifi_awdl() && gPublished == 1 && !gSetEvents && !gEnteredDead);
    baldur_wifi_awdl_enabled(true);
    CHECK(sync(true) == 0);                                     // before the radio is there: accepted, not lost
    CHECK(!gOn && !gEnteredDead && !gSetEvents);
    CHECK(baldur_wifi_awdl_output(packet(100)) == ENETDOWN && !gPackets);
    gUsable = true;
    baldur_wifi_awdl_radio();
    CHECK(gSetEvents == 1 && gOn >= 1 && gLink && gLastAvailable == 1);
    // the user switches Wi-Fi off and on
    int on = gOn;
    gPower = false;
    baldur_wifi_awdl_radio();
    CHECK(gQuiesced == 1 && !gLink && gLastAvailable == 0);
    CHECK(sync(true) == 0 && gOn == on && baldur_wifi_awdl_output(packet(100)) == ENETDOWN);
    gPower = true;
    baldur_wifi_awdl_radio();
    CHECK(gOn == on + 1 && gLink && gSetEvents == 1 && sync(true) == 0);
    // macOS switches the interface off and on
    baldur_wifi_awdl_enabled(false);
    CHECK(gQuiesced == 2 && !gLink);
    on = gOn;
    baldur_wifi_awdl_enabled(true);
    CHECK(sync(true) == 0 && gOn > on && gLink);
    // sleep and wake
    CHECK(gSleepHandler && !gSleepHandler(nullptr, nullptr, kIOMessageSystemWillSleep, nullptr, nullptr, 0) && gQuiesced == 3 && !gLink);
    CHECK(!gSleepHandler(nullptr, nullptr, kIOMessageSystemHasPoweredOn, nullptr, nullptr, 0) && gLastAvailable == 1);
    CHECK(sync(false) == 0 && !gEnteredDead);
    CHECK(sync(true) == 0);
    // the radio fails: from now on nobody enters the core, and nobody gets stuck
    gUsable = false;
    baldur_wifi_awdl_failed();
    CHECK(!gLink && gLastAvailable == 0);
    CHECK(sync(false) == 0 && sync(true) == 0 && baldur_wifi_awdl_output(packet(60)) == ENETDOWN);
    baldur_wifi_awdl_radio();
    baldur_wifi_awdl_enabled(false);
    CHECK(!gEnteredDead && !gPackets);
}
static void half()                                              // awdl0 could not be made
{
    gBootArg = 1;
    gUsable = true;
    gPublishAnswer = "start";
    baldur_wifi_awdl_start();
    baldur_wifi_awdl_radio();
    baldur_wifi_awdl_failed();
    CHECK(!baldur_wifi_awdl() && !gSetEvents && !gOn && !gKernelEvents);
    baldur_wifi_awdl_start();
    CHECK(gPublished == 1);
}
static void up()
{
    gBootArg = 1;
    gUsable = true;
    baldur_wifi_awdl_start();
    baldur_wifi_awdl_enabled(true);
    CHECK(sync(true) == 0 && gOn && gLink && gEvents.rx && gEvents.state_changed && gEvents.action_rx && !gEvents.bt_coex_changed);
}
static void parked()                                            // the core keeps a thread that holds the state's lock
{
    up();
    CHECK(sync(false) == 0);
    gHang = true;
    std::thread([] { (void)sync(true); }).detach();
    while (!gHanging) std::this_thread::yield();
    gDead = true;
    const auto begin = std::chrono::steady_clock::now();
    CHECK(sync(false) == ENXIO);
    baldur_wifi_awdl_failed();
    baldur_wifi_awdl_radio();
    baldur_wifi_awdl_enabled(false);
    CHECK(!gLink && std::chrono::steady_clock::now() - begin < std::chrono::seconds(2));
    // held, but the core is not known to be dead: a limit all the same (3000 of the fake's short sleeps)
    gDead = false;
    CHECK(sync(false) == ENXIO);
}
static void traffic()
{
    up();
    for (size_t n : {14u, 60u, 100u, 290u, 420u, 576u, 577u, 1514u}) {
        std::vector<uint8_t> frame(n, 0x33);
        const int before = gInput;
        gEvents.rx(frame.data(), n);
        CHECK(gInput == before + 1);
        CHECK(baldur_wifi_awdl_output(packet(n)) == 0);
    }
    CHECK(gTx == 8 && gTap == 8 && !gPackets);
    std::vector<uint8_t> big(1600, 0x33);
    gEvents.rx(big.data(), 13);
    gEvents.rx(big.data(), 1515);
    gEvents.rx(nullptr, 100);
    gInputFails = 1;
    gEvents.rx(big.data(), 100);
    CHECK(gInput == 8 && !gPackets);
    CHECK(baldur_wifi_awdl_output(packet(13)) == EINVAL && baldur_wifi_awdl_output(packet(1515)) == EINVAL);
    gTxAnswer = -22;
    CHECK(baldur_wifi_awdl_output(packet(80)) == EINVAL);
    gTxAnswer = -105;
    CHECK(baldur_wifi_awdl_output(packet(80)) == ENOBUFS && !gPackets);
    gNamed = false;                                             // no interface name yet
    gEvents.rx(big.data(), 100);
    CHECK(!gPackets);
    gNamed = true;
    // frames of devices nearby
    nw_wifi_awdl_action_meta meta = {};
    const int memory = gAllocated;
    for (size_t n : {0u, 15u, 16u, 700u, 1500u, 100000u}) {
        std::vector<uint8_t> body(n ? n : 1);
        const uint8_t head[6] = {0x7f, 0x00, 0x17, 0xf2, 0x08, 0x10};
        memcpy(body.data(), head, n < 6 ? 0 : 6);
        gEvents.action_rx(&meta, body.data(), n);
    }
    CHECK(gFrames == 3 && gAllocated == memory);              // 16, 700 and 1500 bytes
}
static void neighbours()
{
    up();
    const uint8_t a[6] = {6, 1, 2, 3, 4, 1}, b[6] = {6, 1, 2, 3, 4, 2}, group[6] = {7, 1, 2, 3, 4, 1};
    uint8_t own[6] = {}, primary[6];
    baldur_wifi_mac(primary);
    sheng_awdl_derive_mac(primary, own);
    auto both = peers({1, 2});
    gAddressed = false;                                         // awdl0 has no IPv6 address yet: kept for later
    presence(a);
    presence(b);
    gEvents.state_changed(&both);
    CHECK(gNeighbours.empty());
    gAddressed = true;
    gEvents.state_changed(&both);
    CHECK(gNeighbours.size() == 2);
    presence(group);
    presence(own);
    auto odd = peers({1}, 7);
    memcpy(odd.peers[odd.peer_count++].mac, own, 6);
    for (uint8_t n : {1, 2}) { auto more = peers({n}); odd.peers[odd.peer_count++] = more.peers[0]; }
    gEvents.state_changed(&odd);
    CHECK(gNeighbours.size() == 2);                             // neither a group's address nor our own
    auto one = peers({2});
    gEvents.state_changed(&one);
    CHECK(gNeighbours.size() == 1);
    // something nearby advertises over Bluetooth (request 229): the core is told that AirDrop looks for peers, and when it no longer does
    uint8_t advertiser[44] = {};
    memcpy(advertiser + 38, b, 6);
    CHECK(gDiscovery == -1);
    CHECK(client(kSet, SHENG_A80211_AWDL_ADVERTISERS, advertiser, sizeof advertiser) == 0 && gDiscovery == 1);
    memset(advertiser + 38, 0, 6);
    CHECK(client(kSet, SHENG_A80211_AWDL_ADVERTISERS, advertiser, sizeof advertiser) == 0 && gDiscovery == 0);
    gPower = false;
    baldur_wifi_awdl_radio();
    CHECK(gNeighbours.empty());
}
static void quiet()                                             // baldur-awdl-find=0: the core never hears that AirDrop looks for peers
{
    gFind = 0;
    up();
    const uint8_t b[6] = {6, 1, 2, 3, 4, 2};
    uint8_t advertiser[44] = {};
    memcpy(advertiser + 38, b, 6);
    CHECK(client(kSet, SHENG_A80211_AWDL_ADVERTISERS, advertiser, sizeof advertiser) == 0 && gDiscovery == -1);
    memset(advertiser + 38, 0, 6);
    CHECK(client(kSet, SHENG_A80211_AWDL_ADVERTISERS, advertiser, sizeof advertiser) == 0 && gDiscovery == -1);
    auto one = peers({2});
    gEvents.state_changed(&one);                                // the status line still reads the core's counters
    CHECK(gPresenceReads == 1 && gDiscovery == -1);
}
static void limits()
{
    up();
    const int memory = gAllocated;
    // every request, both ways, with every kind of length; the buffer is exactly as long as told, so that ASan sees a step too far
    for (int type = 0; type < 640; ++type)
        for (uint32_t n : {0u, 1u, 3u, 4u, 8u, 11u, 12u, 20u, 24u, 44u, 56u, 184u, 400u, 2000u, 0x3c00u})
            for (unsigned long command : {kGet, kSet})
                for (uint8_t fill : {uint8_t(0), uint8_t(0xff), uint8_t(1)}) {
                    std::vector<uint8_t> data(n, fill);
                    data.shrink_to_fit();
                    uint32_t answered = 0;
                    (void)client(command, type, data.data(), n, 0, &answered);
                    CHECK(answered <= n);
                    Request rq = {"awdl0", type, 0, n, 0, n ? reinterpret_cast<user_addr_t>(data.data()) : 0};
                    (void)baldur_wifi_awdl_ioctl(command, &rq);
                    CHECK(rq.length <= (n ? n : 0) || command == kSet || !rq.data);
                }
    CHECK(client(0x1234, 1, nullptr, 0) == EOPNOTSUPP);
    Request rq = {"awdl0", SHENG_A80211_AWDL_SYNC_ENABLED, 0, 12, 0, 1};
    CHECK(baldur_wifi_awdl_ioctl(kSet, &rq) == EFAULT);
    gSuper = 0;
    CHECK(baldur_wifi_awdl_ioctl(kSet, &rq) == EPERM);
    std::vector<uint8_t> huge(0x3c00);
    rq = {"awdl0", SHENG_A80211_AWDL_PEER_DB, 0, 0xffffffffu, 0, reinterpret_cast<user_addr_t>(huge.data())};
    (void)baldur_wifi_awdl_ioctl(kGet, &rq);                    // a length out of this world is cut to the largest request
    CHECK(rq.length == 0xffffffffu || rq.length <= huge.size());
    CHECK(gAllocated == memory && !gPackets);
}
static void crowd()                                             // the worker, macOS, the network stack, the user's switch, then the end
{
    up();
    std::atomic<bool> stop{false};
    std::vector<std::thread> all;
    auto run = [&](std::function<void(unsigned)> f) { all.emplace_back([&, f] { for (unsigned i = 0; !stop; ++i) f(i); }); };
    run([](unsigned i) {                                        // one worker, as in the driver
        std::vector<uint8_t> frame(60 + i % 1400, 0x33);
        gEvents.rx(frame.data(), frame.size());
        auto s = i & 1 ? peers({1, 2, 3}) : peers({2});
        gEvents.state_changed(&s);
        nw_wifi_awdl_action_meta meta = {};
        const uint8_t head[6] = {0x7f, 0x00, 0x17, 0xf2, 0x08, 0x10};
        memcpy(frame.data(), head, 6);
        gEvents.action_rx(&meta, frame.data(), frame.size());
    });
    for (int n = 0; n < 2; ++n) run([](unsigned i) { (void)sync(i & 1); const uint8_t a[6] = {6, 1, 2, 3, 4, uint8_t(1 + i % 3)}; presence(a); });
    run([](unsigned) { uint8_t d[400]; (void)client(kGet, SHENG_A80211_AWDL_SYNC_CHANSEQ, d, sizeof d); });
    run([](unsigned i) { (void)baldur_wifi_awdl_output(packet(60 + i % 1400)); });
    run([](unsigned i) { gPower = i & 1; baldur_wifi_awdl_radio(); std::this_thread::sleep_for(std::chrono::milliseconds(1)); });
    run([](unsigned i) { baldur_wifi_awdl_enabled(i & 1); std::this_thread::sleep_for(std::chrono::milliseconds(2)); });
    run([](unsigned i) { (void)gSleepHandler(nullptr, nullptr, i & 1 ? kIOMessageSystemHasPoweredOn : kIOMessageSystemWillSleep, nullptr, nullptr, 0);
                         std::this_thread::sleep_for(std::chrono::milliseconds(3)); });
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    gDead = true;
    baldur_wifi_awdl_failed();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    stop = true;
    for (auto &t : all) t.join();
    CHECK(!gPackets && !gEnteredDead && gOn && gInput && gTx && gFrames);
}

int main(int count, char **words)
{
    const struct { const char *name; void (*run)(); } all[] = {{"absent", absent}, {"lifetime", lifetime}, {"half", half}, {"parked", parked},
        {"traffic", traffic}, {"neighbours", neighbours}, {"quiet", quiet}, {"limits", limits}, {"crowd", crowd}};
    for (auto &s : all)
        if (count > 1 && !strcmp(words[1], s.name)) {
            s.run();
            fflush(stdout);
            _Exit(0);
        }
    int failed = 0;
    for (auto &s : all) {
        const std::string command = std::string("'") + words[0] + "' " + s.name;
        const int result = system(command.c_str());
        printf("  %-10s %s\n", s.name, result ? "FAILED" : "ok");
        failed += result != 0;
    }
    printf("awdl_host: %d scenario(s) failed\n", failed);
    return failed != 0;
}

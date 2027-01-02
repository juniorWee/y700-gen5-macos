// SPDX-License-Identifier: BSD-2-Clause-Patent
// The whole driver on this computer: BaldurSensors.cpp as it is, on the real GLINK and router code, against a DSP that is written here from
// the protocol. Three parties on real threads: the driver's own two, the link's owner (what BaldurAudio's thread does), and the DSP. The DSP
// reaches the buffers only the way the hardware does: stream entry, context bank, page tables.
//   whole PACK LEVEL [old]        PACK: made by build-baldur-sensors.py --pack
// old: the confirmations are changed on the way into what the driver sent on 2026-12-23. The stream has to end after three samples then, as
// it did on the tablet, or this DSP is too kind to prove anything.
#include "mock_kernel.h"
#include <atomic>
#include <map>
#include <string>
#include <vector>
#include "../BaldurSensors.cpp"

static std::atomic<int> checks{0};
#define CHECK(x) do {if (!(x)) {fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); _exit(1);} ++checks;} while (0)

// ---- the kernel's side of the model ----
static std::map<std::string, uint32_t> arguments;
bool PE_parse_boot_argn(const char *name, void *value, int bytes)
{
    const auto it = arguments.find(name);
    if (it == arguments.end()) return false;
    memcpy(value, &it->second, size_t(bytes));
    return true;
}
static pthread_mutex_t logLock = PTHREAD_MUTEX_INITIALIZER;
static std::string logText;
void IOLog(const char *format, ...)
{
    char line[400];
    va_list list;
    va_start(list, format);
    vsnprintf(line, sizeof line, format, list);
    va_end(list);
    pthread_mutex_lock(&logLock);
    logText += line;
    if (getenv("SHOW")) printf("%7.3f %s", double(mach_absolute_time() % 1000000000000ull) / 1e9, line);
    pthread_mutex_unlock(&logLock);
}
static bool logged(const char *what)
{
    pthread_mutex_lock(&logLock);
    const bool found = logText.find(what) != std::string::npos;
    pthread_mutex_unlock(&logLock);
    return found;
}
static std::string property;
bool IORegistryEntry::setProperty(const char *name, const char *text)
{
    CHECK(!strcmp(name, "baldur-sensors"));
    pthread_mutex_lock(&logLock);
    property = text;
    pthread_mutex_unlock(&logLock);
    return true;
}
alignas(4096) static uint8_t sharedMemory[BA_SMEM_BYTES];
alignas(4096) static uint32_t smmuRegisters[kSmmuBytes / 4];
void *sim_physical(uint64_t pa, uint64_t)
{
    return pa == BA_SMEM_PA ? static_cast<void *>(sharedMemory) : pa == kSmmuPa ? static_cast<void *>(smmuRegisters) : nullptr;
}
static std::atomic<bool> lit{true};
static std::atomic<uint32_t> turnedTo{0}, turnCalls{0};
extern "C" bool baldur_screen_lit(void) {return lit;}
static const bool portrait = getenv("PORTRAIT") != nullptr;        // PanelHold.cpp takes four directions instead of PanelTurn.cpp two
extern "C" void baldur_panel_turn_request(uint32_t turn, bool fromSensor) {CHECK(fromSensor && !portrait); turnedTo = turn; ++turnCalls;}
extern "C" bool baldur_panel_portrait(void) {return portrait;}
extern "C" void baldur_panel_held(uint32_t held) {CHECK(portrait); turnedTo = held ? held : 360; ++turnCalls;}
extern "C" void boot_log_flush_now(void) {}
static std::atomic<bool> coverWanted{false};                        // BaldurScreen.cpp is tested by BaldurPlatform/tests/screen.cpp
static std::atomic<int> coverTold{-1};
extern "C" bool baldur_screen_cover_wanted(void) {return coverWanted;}
extern "C" void baldur_screen_cover(bool near) {coverTold = near;}
static std::atomic<int> lightTold{-1};                              // BaldurLight.cpp is tested by light_host.cpp
static std::atomic<bool> lightOn{false};
extern "C" uint32_t baldur_light_level(void) {uint32_t v = 0; return PE_parse_boot_argn("baldur-light", &v, 4) ? v : 0;}
extern "C" void baldur_light_sample(int32_t millilux) {CHECK(baldur_light_level()); lightTold = millilux;}
extern "C" uint32_t baldur_light_tick(uint64_t, bool on) {CHECK(baldur_light_level()); lightOn = on; return on ? 30 : 500;}

// ---- the link ----
static uint32_t indices[4];
alignas(8) static uint8_t toDsp[0x4000], fromDsp[0x4000];
static QcomGlink ours, theirs;
static std::atomic<uint32_t> dspState{2};
static std::atomic<bool> ownerWoken{false}, stopAll{false};
static void wakeOwner() {ownerWoken = true;}
static void *owner(void *)                                          // as BaldurAudio: poll, then nap
{
    while (!stopAll) {
        (void)qcom_glink_poll(&ours);
        baldur_sensors_service(dspState);
        const uint32_t ms = baldur_sensors_pace(250);
        CHECK(ms >= 1 && ms <= 250);
        for (uint32_t i = 0; i < ms * 4 && !ownerWoken; ++i) usleep(250);
        ownerWoken = false;
    }
    return nullptr;
}

// ---- the DSP ----
struct Dsp {
    QcomGlinkChannel *router, *files;
    uint8_t routerStore[16 * 2048], filesStore[16 * 512];
    std::vector<std::vector<uint8_t>> routerIn, filesIn;
    QcomQrtr qrtr;
    unsigned attached = 0, opened = 0, registered = 0, inits = 0, releases = 0, starts = 0, stops = 0, searches = 0, samples = 0;
    uint32_t clientNode = 0, clientPort = 0;
    bool streaming = false, hubOffered = false, loseFirst = true;
    bool next2 = false, light = false;
    uint32_t lightPort = 0, coverPort = 0;
    bool cover = false;
    int magnetSent = -1;
    int luxSent = -1;
    uint64_t nextSample = 0;
    uint8_t message[40];
} dsp;
static std::atomic<int> gravityX{-9807}, gravityY{200}, gravityZ{900};
static std::atomic<int> room{250};                                   // lux
static std::atomic<unsigned> lightStarts{0}, lightStops{0};
static std::atomic<int> magnet{0}, magnetStatus{3};
static std::atomic<unsigned> coverStarts{0}, coverStops{0};
static std::atomic<unsigned> dspStarts{0}, dspStops{0}, dspSamples{0}, dspAttached{0};
static std::atomic<bool> filesDone{false};
static std::atomic<unsigned> dspHeard{0};                            // messages of ours, router and files

static bool oldForm;
static uint32_t rd32(const uint8_t *p) {uint32_t v; memcpy(&v, p, 4); return v;}
static uint64_t rd64(const uint8_t *p) {uint64_t v; memcpy(&v, p, 8); return v;}
static void wr32(uint8_t *p, uint32_t v) {memcpy(p, &v, 4);}

// The DSP's router: counts what it has sent to our port, asks for a confirmation with the fifth packet, holds everything after the tenth until
// a RESUME_TX names that port (Linux net/qrtr; the count of ten was seen from Qualcomm firmware by UniXNU-piano).
struct PortFlow {uint32_t pending, asked; std::vector<std::vector<uint8_t>> held;};
static std::map<uint32_t, PortFlow> flows;                          // for each port of ours
static std::atomic<uint32_t> flowHeld{0}, flowResumed{0}, flowWrong{0};
static int dspSends(void *, const uint8_t *p, uint32_t n)
{
    std::vector<uint8_t> v(p, p + n);
    if (rd32(p + 4) == QCOM_QRTR_DATA) {
        PortFlow &flow = flows[rd32(p + 28)];
        if (flow.pending >= 10) {
            flow.held.push_back(v);
            flowHeld = uint32_t(flow.held.size());
            return 0;
        }
        if (++flow.pending == 5) {
            wr32(&v[16], 1);
            ++flow.asked;
        }
    }
    int rc = QcomGlinkAgain;
    for (int i = 0; i < 5000 && (rc = qcom_glink_send(&theirs, dsp.router, v.data(), n)) == QcomGlinkAgain; ++i) {(void)qcom_glink_poll(&theirs); usleep(200);}
    return rc;
}
static void dspResumes(std::vector<uint8_t> v)
{
    CHECK(v.size() == 52 && rd32(&v[20]) == 20 && rd32(&v[8]) == 1 && rd32(&v[16]) == 0);
    if (oldForm) {
        wr32(&v[36], 5); wr32(&v[40], 19);                          // names the sender, from control port to control port
        wr32(&v[12], QCOM_QRTR_PORT_CTRL); wr32(&v[28], QCOM_QRTR_PORT_CTRL);
    }
    if (rd32(&v[32]) != QCOM_QRTR_RESUME_TX || rd32(&v[36]) != dsp.clientNode || (rd32(&v[40]) != dsp.clientPort && rd32(&v[40]) != dsp.lightPort && rd32(&v[40]) != dsp.coverPort)) {
        ++flowWrong;
        return;
    }
    PortFlow &flow = flows[rd32(&v[40])];
    if (!oldForm) CHECK(rd32(&v[12]) == rd32(&v[40]) && rd32(&v[24]) == 5 && rd32(&v[28]) == 19);
    ++flowResumed;
    flow.pending = 0;
    std::vector<std::vector<uint8_t>> held;
    held.swap(flow.held);
    flowHeld = 0;
    for (const auto &h : held) CHECK(!dspSends(nullptr, h.data(), uint32_t(h.size())));
}

static uint8_t *reach(uint64_t address)                             // one byte as the hardware finds it
{
    CHECK(address >> 56 == 3 && !(address >> 32 & 0xffffff));
    const uint32_t va = uint32_t(address), stream = 0x1003;
    for (uint32_t i = 0; i < (smmuRegisters[8] & 0xff); ++i) {
        const uint32_t m = smmuRegisters[(0x800 + 4 * i) / 4];
        if (!(m >> 31) || ((m ^ stream) & 0x7fff & ~(m >> 16))) continue;
        const uint32_t *bank = smmuRegisters + (128 + (smmuRegisters[(0xc00 + 4 * i) / 4] & 0xff)) * 0x1000 / 4;
        CHECK((bank[0] & 1) && (bank[0x30 / 4] & 63) == 32);
        uint64_t at = (uint64_t(bank[0x24 / 4] & 0xffff) << 32) | bank[0x20 / 4];
        for (unsigned shift = 30;; shift -= 9) {
            const uint64_t e = reinterpret_cast<const uint64_t *>(at)[(va >> shift) & 511];
            CHECK((e & 3) == 3);
            at = e & 0xfffffffff000ull;
            if (shift == 12) return reinterpret_cast<uint8_t *>(at) + (va & 4095);
        }
    }
    CHECK(!"no stream entry");
    return nullptr;
}
static void fetch(void *to, uint64_t from, uint32_t n) {for (uint32_t i = 0; i < n; ++i) static_cast<uint8_t *>(to)[i] = *reach(from + i);}
static void store(uint64_t to, const void *from, uint32_t n) {for (uint32_t i = 0; i < n; ++i) *reach(to + i) = static_cast<const uint8_t *>(from)[i];}

struct Buffer {uint64_t at; uint32_t length;};
static std::vector<Buffer> buffers(const uint8_t *m)                // of an invoke, out of its metadata
{
    const uint32_t sc = rd32(m + 20), n = (sc >> 16 & 255) + (sc >> 8 & 255);
    const uint64_t meta = rd64(m + 24);
    CHECK(rd64(m + 32) == 4096);
    std::vector<uint8_t> raw(n * 40 + 1);
    fetch(raw.data(), meta, n * 40);
    std::vector<Buffer> b;
    for (uint32_t i = 0; i < n; ++i) {
        const uint64_t pv = rd64(&raw[i * 16]), length = rd64(&raw[i * 16 + 8]), page = rd64(&raw[n * 24 + i * 16]), size = rd64(&raw[n * 24 + i * 16 + 8]);
        CHECK(!length || (page && !(page & 4095) && (pv & 4095) + length <= size));
        b.push_back({page + (pv & 4095), uint32_t(length)});
    }
    return b;
}
static void reply(const uint8_t *m, int32_t value)
{
    uint8_t r[16] = {};
    memcpy(r, m + 8, 8);
    wr32(r + 8, uint32_t(value));
    for (int i = 0; i < 1000 && qcom_glink_send(&theirs, dsp.files, r, 16) == QcomGlinkAgain; ++i) {(void)qcom_glink_poll(&theirs); usleep(200);}
}

static void dspPoll()
{
    (void)qcom_glink_poll(&theirs);
    while (!dsp.filesIn.empty()) {
        const std::vector<uint8_t> v = dsp.filesIn.front();
        dsp.filesIn.erase(dsp.filesIn.begin());
        ++dspHeard;
        CHECK(v.size() == 40);
        const uint8_t *m = v.data();
        const uint32_t handle = rd32(m + 16), sc = rd32(m + 20), method = sc >> 24 & 31;
        const std::vector<Buffer> b = buffers(m);
        if (handle == 1 && method == 0) {
            CHECK(rd32(m) == 0);
            ++dsp.attached;
            ++dspAttached;
            reply(m, 0);
        } else if (handle == 1 && method == 1) {
            ++dsp.releases;
            reply(m, 0);
        } else if (handle == 0 && method == 0) {
            char name[64] = {};
            CHECK(b.size() == 4 && b[1].length < sizeof name);
            fetch(name, b[1].at, b[1].length);
            CHECK(!strcmp(name, "adsp_default_listener"));
            ++dsp.opened;
            const uint32_t out[2] = {77, 0};
            store(b[2].at, out, 8);
            reply(m, 0);
        } else if (handle == 77) {
            ++dsp.registered;
            reply(m, 0);
        } else if (handle == 0 && method == 1) {
            reply(m, 0);
        } else if (handle == 3 && method == 3) {
            ++dsp.inits;
            reply(m, 0);
        } else if (handle == 3 && method == 4) {
            CHECK(!dsp.next2);
            memcpy(dsp.message, m, 40);
            dsp.next2 = true;
        } else {
            CHECK(!"an invoke nobody knows");
        }
    }
}
static uint32_t callNumber;
// One call of the DSP to us through the waiting next2; returns the result and the out buffers.
static int32_t call(uint32_t handle, uint32_t method, const std::vector<std::string> &in, const std::vector<uint32_t> &outSizes, std::vector<std::string> *out)
{
    for (int i = 0; i < 40000 && !dsp.next2; ++i) {dspPoll(); usleep(100);}
    CHECK(dsp.next2);
    std::vector<uint8_t> blob;
    const auto word = [&](uint32_t v) {blob.insert(blob.end(), reinterpret_cast<uint8_t *>(&v), reinterpret_cast<uint8_t *>(&v) + 4);};
    std::vector<std::string> all = in;
    uint32_t id = method;
    if (method >= 31) {
        all[0].insert(0, reinterpret_cast<const char *>(&method), 4);
        id = 31;
    }
    for (const std::string &s : all) {
        word(uint32_t(s.size()));
        if (s.empty()) continue;
        while (blob.size() & 7) blob.push_back(0);
        blob.insert(blob.end(), s.begin(), s.end());
    }
    for (const uint32_t n : outSizes) word(n);
    std::vector<Buffer> b = buffers(dsp.message);
    CHECK(b.size() == 4 && b[2].length == 16 && b[3].length >= blob.size());
    const uint32_t head[4] = {++callNumber, handle, id << 24 | uint32_t(all.size()) << 16 | uint32_t(outSizes.size()) << 8, uint32_t(blob.size())};
    store(b[2].at, head, 16);
    store(b[3].at, blob.data(), uint32_t(blob.size()));
    dsp.next2 = false;
    reply(dsp.message, 0);
    for (int i = 0; i < 40000 && !dsp.next2; ++i) {dspPoll(); usleep(100);}
    CHECK(dsp.next2);                                               // the answer comes with the next next2
    b = buffers(dsp.message);
    uint32_t back[4];
    fetch(back, b[0].at, 16);
    CHECK(back[0] == callNumber && back[2] == b[1].length);
    if (out) out->clear();
    if (back[1]) {
        CHECK(!b[1].length);
        return int32_t(back[1]);
    }
    std::vector<uint8_t> a(b[1].length + 1);
    fetch(a.data(), b[1].at, b[1].length);
    uint32_t at = 0;
    for (const uint32_t n : outSizes) {
        CHECK(at + 4 <= b[1].length && rd32(&a[at]) == n);
        at += 4;
        if (n) at = (at + 7) & ~7u;
        CHECK(at + n <= b[1].length);
        if (out) out->emplace_back(reinterpret_cast<char *>(&a[at]), n);
        at += n;
    }
    return 0;
}
static std::string words(std::initializer_list<uint32_t> v) {return {reinterpret_cast<const char *>(v.begin()), v.size() * 4};}
static std::string text(const char *s) {return {s, strlen(s) + 1};}

static std::string readFile(const char *path)
{
    std::vector<std::string> out;
    CHECK(!call(1, 0, {words({uint32_t(strlen(path) + 1), 2}), text(path), text("r")}, {4}, &out));
    const uint32_t fd = rd32(reinterpret_cast<const uint8_t *>(out[0].data()));
    std::string whole;
    for (;;) {
        CHECK(!call(1, 4, {words({fd, 4096})}, {8, 4096}, &out));
        const uint32_t n = rd32(reinterpret_cast<const uint8_t *>(out[0].data())), end = rd32(reinterpret_cast<const uint8_t *>(out[0].data()) + 4);
        whole += out[1].substr(0, n);
        if (end) break;
    }
    CHECK(!call(1, 3, {words({fd})}, {}, nullptr));
    return whole;
}
static void readEverything()                                        // what the sensor domain does with its files
{
    std::vector<std::string> out;
    CHECK(!call(0, 0, {words({9, 16}), text("apps_std")}, {8, 16}, &out) && rd32(reinterpret_cast<const uint8_t *>(out[0].data())) == 1);
    CHECK(readFile("/vendor/etc/sensors/sns_reg_config").size() > 0);
    CHECK(call(1, 0, {words({10, 2}), text("/nowhere"), text("r")}, {4}, &out) != 0);
    CHECK(call(1, 0, {words({40, 2}), text("/persist/sensors/registry/registry/new"), text("w")}, {4}, &out) != 0);     // read only
    const char *dir = "/mnt/vendor/persist/sensors/registry/registry";
    CHECK(!call(1, 26, {words({uint32_t(strlen(dir) + 1)}), text(dir)}, {8}, &out));
    const std::string handle = out[0];
    unsigned files = 0;
    uint64_t bytes = 0;
    for (;;) {
        CHECK(!call(1, 28, {handle}, {264}, &out));
        if (rd32(reinterpret_cast<const uint8_t *>(out[0].data()) + 260)) break;
        bytes += readFile((std::string(dir) + "/" + (out[0].c_str() + 4)).c_str()).size();
        ++files;
    }
    CHECK(files && bytes);
    CHECK(!call(1, 27, {handle}, {}, nullptr));
    printf("the DSP read %u registry files, %llu bytes, in %u calls\n", files, static_cast<unsigned long long>(bytes), callNumber);
}

static const SscSuid kAccel = {0x1111222233334444ull, 0x5555666677778888ull}, kStk = {0x9999aaaabbbbccccull, 0xddddeeeeffff0000ull}, kHall = {0x0123456789abcdefull, 0xfedcba9876543210ull};
static void hubSendsQmi(uint32_t to, const uint8_t *q, uint32_t n) {CHECK(!qcom_qrtr_send_data(&dsp.qrtr, 19, dsp.clientNode, to, q, n));}
static void hubEvent(const SscSuid &from, uint32_t id, const uint8_t *payload, uint32_t length, uint32_t to = 0)
{
    uint8_t m[512], f[560];
    SpbOut o;
    spb_out(&o, m, sizeof m);
    uint32_t mark = spb_open(&o, 1);
    spb_put_fixed64(&o, 1, from.low);
    spb_put_fixed64(&o, 2, from.high);
    spb_close(&o, mark);
    mark = spb_open(&o, 2);
    spb_put_fixed32(&o, 1, id);
    spb_put_fixed64(&o, 2, mach_absolute_time());
    spb_put_bytes(&o, 3, payload, length);
    spb_close(&o, mark);
    const uint32_t n = spb_done(&o);
    const uint8_t head[] = {4, 0, 0, 0x21, 0, uint8_t(n + 5), uint8_t((n + 5) >> 8), 2, uint8_t(n + 2), uint8_t((n + 2) >> 8), uint8_t(n), uint8_t(n >> 8)};
    memcpy(f, head, sizeof head);
    memcpy(f + sizeof head, m, n);
    hubSendsQmi(to ? to : dsp.clientPort, f, uint32_t(sizeof head + n));
}
static void hubReceives(void *, QcomQrtr *, uint32_t port, uint32_t node, uint32_t from, const uint8_t *data, uint32_t length)
{
    CHECK(port == 19 && length > 12 && data[0] == 0 && data[3] == 0x20);
    dsp.clientNode = node;
    const bool forLight = from == 0x4e02, forCover = from == 0x4e03;
    CHECK(forLight || forCover || from == 0x4e01);
    (forLight ? dsp.lightPort : forCover ? dsp.coverPort : dsp.clientPort) = from;
    const SscSuid &whose = forLight ? kStk : forCover ? kHall : kAccel;
    uint32_t id = 0, field, wire;
    SpbIn in;
    spb_in(&in, data + 12, length - 12);
    while (spb_next(&in, &field, &wire) == 1) if (field == 2) CHECK(!spb_fixed32_value(&in, wire, &id)); else CHECK(!spb_skip(&in, wire));
    const uint8_t good[] = {2, data[1], data[2], 0x20, 0, 7, 0, 2, 4, 0, 0, 0, 0, 0};
    hubSendsQmi(from, good, sizeof good);
    if (id == 512) {
        const char *kind = forLight ? "ambient_light" : forCover ? "hall" : "accel";
        CHECK(std::string(reinterpret_cast<const char *>(data), length).find(kind) != std::string::npos);
        uint8_t p[64];
        SpbOut o;
        spb_out(&o, p, sizeof p);
        spb_put_string(&o, 1, kind);
        const uint32_t mark = spb_open(&o, 2);
        spb_put_fixed64(&o, 1, whose.low);
        spb_put_fixed64(&o, 2, whose.high);
        spb_close(&o, mark);
        ++dsp.searches;
        hubEvent(ssc_suid_lookup, 768, p, spb_done(&o), from);
    } else if (forLight) {
        CHECK(id == 514 || id == 10);
        dsp.light = id == 514;
        dsp.luxSent = -1;
        ++(dsp.light ? lightStarts : lightStops);
    } else if (forCover) {
        CHECK(id == 514 || id == 10);
        dsp.cover = id == 514;
        dsp.magnetSent = -1;
        ++(dsp.cover ? coverStarts : coverStops);
    } else if (id == 513) {
        dsp.streaming = !dsp.loseFirst;                             // the first stream stays silent once, as seen on another tablet
        dsp.loseFirst = false;
        for (uint32_t i = 0; dsp.streaming && i < 4; ++i) {         // the sensor's settings and calibration come before the samples
            static const uint8_t setting[] = {0x0d, 0, 0, 0x20, 0x41};
            hubEvent(kAccel, i & 1 ? 1022 : 768, setting, sizeof setting);
        }
        ++dspStarts;
    } else {
        CHECK(id == 10);
        dsp.streaming = false;
        ++dspStops;
    }
}
static void *dspThread(void *)
{
    while (!stopAll && !(dsp.router->up && dsp.files->up)) {(void)qcom_glink_poll(&theirs); usleep(200);}
    if (stopAll) return nullptr;
    qcom_qrtr_start(&dsp.qrtr);
    bool read = false;
    while (!stopAll) {
        dspPoll();
        while (!dsp.routerIn.empty()) {
            const std::vector<uint8_t> v = dsp.routerIn.front();
            dsp.routerIn.erase(dsp.routerIn.begin());
            ++dspHeard;
            if (rd32(&v[4]) == QCOM_QRTR_RESUME_TX) dspResumes(v);
            else CHECK(!qcom_qrtr_receive(&dsp.qrtr, v.data(), uint32_t(v.size())));
        }
        if (dsp.next2 && !read) {
            read = true;
            readEverything();
            CHECK(!qcom_qrtr_add_service(&dsp.qrtr, 400, 1, 19, hubReceives, nullptr));
            filesDone = true;
        }
        if (dsp.streaming && mach_absolute_time() > dsp.nextSample) {
            dsp.nextSample = mach_absolute_time() + 100000000;
            const float v[3] = {float(gravityX) / 1000, float(gravityY) / 1000, float(gravityZ) / 1000};
            uint8_t p[32];
            SpbOut o;
            spb_out(&o, p, sizeof p);
            spb_put_bytes(&o, 1, v, sizeof v);
            spb_put_varint(&o, 2, 3);
            hubEvent(kAccel, 1025, p, spb_done(&o));
            ++dspSamples;
        }
        if (dsp.light && dsp.luxSent != room) {                     // on change
            dsp.luxSent = room;
            const float v[2] = {float(dsp.luxSent), 1};
            uint8_t p[32];
            SpbOut o;
            spb_out(&o, p, sizeof p);
            spb_put_bytes(&o, 1, v, sizeof v);
            spb_put_varint(&o, 2, 3);
            hubEvent(kStk, 1025, p, spb_done(&o), dsp.lightPort);
        }
        if (dsp.cover && dsp.magnetSent != magnet) {
            dsp.magnetSent = magnet;
            uint8_t p[16];
            SpbOut o;
            spb_out(&o, p, sizeof p);
            spb_put_varint(&o, 1, uint64_t(dsp.magnetSent));
            spb_put_varint(&o, 2, uint64_t(magnetStatus.load()));
            hubEvent(kHall, 770, p, spb_done(&o), dsp.coverPort);
        }
        usleep(200);
    }
    return nullptr;
}
template <typename F> static bool soon(unsigned ms, F done)
{
    for (unsigned i = 0; i < ms; ++i) {
        if (done()) return true;
        usleep(1000);
    }
    return done();
}
extern "C" int pack_load(const char *path);

int main(int argc, char **argv)
{
    CHECK(argc == 3 || argc == 4);
    oldForm = argc == 4;
    dsp.loseFirst = !oldForm;
    CHECK(!pack_load(argv[1]));
    const uint32_t level = uint32_t(atoi(argv[2]));
    if (level) arguments["baldur-sensors"] = level;
    const bool light = getenv("LIGHT") != nullptr;
    if (light) arguments["baldur-light"] = 1;
    const bool cover = getenv("COVER") != nullptr;
    coverWanted = cover;
    smmuRegisters[8] = 122;
    smmuRegisters[9] = 81 | 6u << 28;

    baldur_sensors_start();
    baldur_sensors_service(2);                                      // before the link: nothing happens
    CHECK(baldur_sensors_pace(250) == 250);
    const QcomGlinkFifo a = {&indices[0], &indices[1], toDsp, sizeof toDsp}, b = {&indices[2], &indices[3], fromDsp, sizeof fromDsp};
    qcom_glink_init(&ours, a, b, [](void *) {}, nullptr);
    qcom_glink_init(&theirs, b, a, [](void *) {}, nullptr);
    baldur_sensors_link(&ours, wakeOwner);
    static const QcomGlinkClient routerClient = {[](void *, QcomGlinkChannel *, int) {}, [](void *, QcomGlinkChannel *, const uint8_t *d, uint32_t n) {dsp.routerIn.emplace_back(d, d + n);}};
    static const QcomGlinkClient filesClient = {[](void *, QcomGlinkChannel *, int) {}, [](void *, QcomGlinkChannel *, const uint8_t *d, uint32_t n) {dsp.filesIn.emplace_back(d, d + n);}};
    dsp.router = qcom_glink_channel(&theirs, "IPCRTR", 2048, 16, dsp.routerStore, &routerClient, nullptr, 1);
    dsp.files = qcom_glink_channel(&theirs, "fastrpcglink-apps-dsp", 512, 16, dsp.filesStore, &filesClient, nullptr, 1);
    qcom_qrtr_init(&dsp.qrtr, 5, dspSends, nullptr);
    pthread_t one, two;
    pthread_create(&one, nullptr, owner, nullptr);
    pthread_create(&two, nullptr, dspThread, nullptr);

    if (level != 2 || !baldur_sensors_pack_len) {                  // 0: silence. 1, or no files: the router only, nothing asked, nothing written
        usleep(2000000);
        CHECK(!dspAttached && !dspStarts && !turnCalls);
        for (uint32_t i = 0; i < 128; ++i) CHECK(!smmuRegisters[(0x800 + 4 * i) / 4]);
        CHECK(level ? logged("BALDUR Sensors: router open") : logText.empty());
        stopAll = true;
        pthread_join(one, nullptr);
        pthread_join(two, nullptr);
        printf("whole, level %u, %u bytes of files: %d checks passed\n", level, baldur_sensors_pack_len, checks.load());
        return 0;
    }
    const uint64_t began = mach_absolute_time();
    CHECK(soon(30000, [] {return filesDone.load();}));
    printf("files served %.2f s after the link\n", double(mach_absolute_time() - began) / 1e9);
    if (oldForm) {                                                  // the tablet's log of 2026-12-23
        CHECK(soon(12000, [] {return logged("no answer to request (3)") && logged("no answer to request (2)");}));
        CHECK(logged("no samples, switched off and on again; so far (3)") && !turnCalls && flowWrong >= 1 && !flowResumed && flowHeld);
        stopAll = true;
        pthread_join(one, nullptr);
        pthread_join(two, nullptr);
        printf("whole, the old confirmations: stops after three samples, %u packets held, as on the tablet\n", flowHeld.load());
        return 0;
    }
    CHECK(soon(15000, [] {return turnedTo == 90u;}));               // left edge up; the lost first stream costs five seconds
    CHECK(dspStarts == 2 && dspStops == 1 && turnCalls == 1);
    CHECK(light ? lightStarts == 1 && lightTold == 250000 && lightOn : !lightStarts && !dsp.lightPort);
    for (int i = 0; light && i < 60; ++i) {                         // far more than the ten packets the router lets through without a confirmation
        room = 300 + i;
        CHECK(soon(1000, [i] {return lightTold == (300 + i) * 1000;}));
    }
    CHECK(cover ? soon(3000, [] {return coverTold == 0;}) && coverStarts == 1 : !dsp.coverPort);        // where it is: said once at the start
    gravityX = 9807;
    CHECK(soon(3000, [] {return turnedTo == 270u;}));
    gravityX = 0; gravityZ = 9807;                                  // laid on the table, then picked up as it was
    usleep(1500000);
    gravityX = 9700; gravityZ = 1000;
    usleep(1500000);
    CHECK(turnCalls == 2);
    gravityX = 100; gravityY = 9800;                                // upright: stays
    usleep(1000000);
    CHECK(portrait ? turnCalls == 3 && turnedTo == 360 : turnCalls == 2 && turnedTo == 270);
    const uint32_t callsBefore = turnCalls;
    lit = false;
    CHECK(soon(3000, [] {return dspStops == 2;}));
    CHECK(!light || soon(1000, [] {return lightStops == 1 && !lightOn;}));
    usleep(300000);
    const unsigned before = dspSamples;
    gravityX = -9807; gravityY = 0;
    usleep(1500000);
    CHECK(dspSamples == before && turnCalls == callsBefore);
    for (int i = 0; cover && i < 30; ++i) {                         // dark is when it matters; and more often than the router lets through unconfirmed
        magnet = !magnet;
        CHECK(soon(1000, [] {return coverTold == magnet;}));
    }
    if (cover) {                                                    // one that the sensor does not trust itself is not passed on
        magnetStatus = 0;
        magnet = 1;
        usleep(700000);
        CHECK(coverTold == 0 && coverStarts == 1 && !coverStops);
        coverWanted = false;                                        // the switch turned off in the dark
        CHECK(soon(3000, [] {return coverStops == 1;}));
    }
    lit = true;
    CHECK(soon(3000, [] {return turnedTo == 90u;}));
    CHECK(!light || (soon(1000, [] {return lightStarts == 2 && lightOn;}) && lightTold == 359000));
    CHECK(soon(4000, [] {pthread_mutex_lock(&logLock); const bool ok = property.find("streaming; x -98") == 0; pthread_mutex_unlock(&logLock); return ok;}));
    printf("property: %s\n", property.c_str());
    CHECK((property.find("; magnet near, status 0, 32 values") != std::string::npos) == cover);     // the last one, which the sensor did not trust
    CHECK(flowResumed >= 10 && !flowWrong && !flowHeld && logged("BALDUR Sensors: streaming: hub: 20 samples") && !logged("no answer"));
    // A sleep: yes only once the DSP has switched everything off, the magnet too, and no message is under way. Then not a word until it is over.
    coverWanted = cover;
    CHECK(!cover || soon(3000, [] {return coverStarts == 2;}));
    CHECK(!baldur_sensors_rest(true, 0));                           // it streams: not at once
    CHECK(baldur_sensors_rest(true, 5000) && dspStops == dspStarts && lightStops == lightStarts && coverStops == coverStarts);
    const unsigned asleep = dspSamples, heard = dspHeard;
    usleep(1500000);
    CHECK(dspSamples == asleep && dspHeard == heard && !baldur_sensors_dead());
    const unsigned starts = dspStarts;
    CHECK(baldur_sensors_rest(false, 0) && soon(3000, [starts] {return dspStarts == starts + 1;}));
    CHECK(!cover || soon(3000, [] {return coverStarts == 3;}));
    dspState = 3;                                                   // the DSP crashes
    CHECK(soon(3000, [] {return logged("no more sensors in this boot") && logged("files: ended, the DSP crashed");}));
    CHECK(baldur_sensors_pace(250) == 250 && !ours.broken && !dsp.releases);
    CHECK(baldur_sensors_dead() && baldur_sensors_rest(true, 0));   // nobody waits for us any more
    stopAll = true;
    pthread_join(one, nullptr);
    pthread_join(two, nullptr);
    printf("whole, level 2: %d checks passed\n", checks.load());
}

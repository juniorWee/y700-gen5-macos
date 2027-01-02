// SPDX-License-Identifier: BSD-2-Clause-Patent
// PanelScan.cpp as it is, with threads and in real time, against an imitated display controller: it counts lines and frames from the registers it is
// given, takes new ones over at the end of a frame, and is given the values the boot loader leaves on the tablet (docs/baldur-gpu-display.md, test 26).
// Each case is a process of its own; half a minute in all. With an argument it prints the driver's log lines.
// A case that fails while the Mac let a thread wait too long is repeated ("disturbed").
//   xcrun clang++ -std=c++20 -O1 -Wall -Wextra -Wno-bitwise-op-parentheses -Istub_scan -I.. -I../../BaldurQcom panel_scan.cpp -x c++ ../../BaldurQcom/QcomRpmh.c ../../BaldurQcom/RpmhTurn.c ../../BaldurQcom/PmicBus.c -o /tmp/panel_scan && /tmp/panel_scan
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include <cstdlib>
#include "../PanelScan.cpp"
#include "../../BaldurDp/BaldurDpDirect.h"                            // the DisplayPort driver's table, as the monitor's stream has it (log 195)

static const char *gCase = "";
static unsigned long checks;
#define CHECK(ok) do {if (!(ok)) {printf("%s: %s line %d: %s\n", gCase, testDisturbed ? "disturbed" : "FAILED", __LINE__, #ok); fflush(stdout); _exit(testDisturbed ? 2 : 1);} ++checks;} while (0)

uint64_t testSkew;
void (*testWhileWaiting)();
static std::map<std::string, uint32_t> arguments;
extern "C" int PE_parse_boot_argn(const char *name, void *out, int bytes)
{
    const auto at = arguments.find(name);
    if (at == arguments.end()) return 0;
    CHECK(bytes == 4);
    memcpy(out, &at->second, 4);
    return 1;
}
static bool verbose;
extern "C" void testLog(const char *format, ...)
{
    if (!verbose) return;
    va_list a;
    va_start(a, format);
    vprintf(format, a);
    va_end(a);
}

// ---- the display controller -----------------------------------------------------------------------------------------------------------

// Only ever longer, and read without a lock while another thread adds to it.
static struct {uint64_t at; uint8_t *p;} regions[64];
static uint32_t regionCount;
static std::mutex regionLock;
static uint8_t *region(uint64_t at)
{
    for (uint32_t i = __atomic_load_n(&regionCount, __ATOMIC_ACQUIRE); i-- > 0;) if (regions[i].at == at) return regions[i].p;
    return nullptr;
}
static uint8_t *addRegion(uint64_t at, uint8_t *p)
{
    CHECK(regionCount < 64);
    regions[regionCount].at = at, regions[regionCount].p = p;
    __atomic_store_n(&regionCount, regionCount + 1, __ATOMIC_RELEASE);
    return p;
}
static void setRegion(uint64_t at, uint8_t *p)                      // another one in its place, before the driver starts
{
    for (uint32_t i = 0; i < regionCount; ++i) if (regions[i].at == at) {
        regions[i].p = p;
        return;
    }
    (void)addRegion(at, p);
}
extern "C" vm_offset_t ml_io_map(vm_offset_t at, vm_size_t bytes)
{
    const std::lock_guard guard(regionLock);
    uint8_t *p = region(at);
    return reinterpret_cast<vm_offset_t>(p ? p : addRegion(at, static_cast<uint8_t *>(calloc(1, bytes))));
}
static volatile uint32_t &reg(uint64_t base, uint32_t at) { return *reinterpret_cast<volatile uint32_t *>(region(base) + at); }
// What the hardware changes by itself in a register that the driver writes as well. A write of the driver in between stays, and the hardware looks again.
static bool turnsInto(uint64_t base, uint32_t at, uint32_t was, uint32_t is)
{
    return __atomic_compare_exchange_n(&reg(base, at), &was, is, false, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
}
// The controller's registers twice: the driver's view goes away while their clock stands still. On the tablet the bus would hang, here it ends the test.
static uint8_t *gController, *gDriverView;
static volatile uint32_t &mdp(uint32_t at) { return *reinterpret_cast<volatile uint32_t *>(gController + at); }
static void mapController()
{
    if (gController) return;
    char name[32];
    snprintf(name, sizeof name, "/panel-%d", getpid());
    const int file = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
    shm_unlink(name);
    CHECK(file >= 0 && !ftruncate(file, kMdpBytes));
    gController = static_cast<uint8_t *>(mmap(nullptr, kMdpBytes, PROT_READ | PROT_WRITE, MAP_SHARED, file, 0));
    gDriverView = static_cast<uint8_t *>(mmap(nullptr, kMdpBytes, PROT_READ | PROT_WRITE, MAP_SHARED, file, 0));
    CHECK(gController != MAP_FAILED && gDriverView != MAP_FAILED);
    const std::lock_guard guard(regionLock);
    (void)addRegion(kMdp, gDriverView);
}
constexpr uint32_t kLinkClocks[] = {0x8004, 0x8008, 0x8044, 0x8048, 0x804c, 0x8050, 0x8054, 0x8058}, kOwnClocks[] = {0x8010, 0x8020, 0x8040};
static bool runs(uint32_t clock) { return !(reg(kDispCc, clock) >> 31); }

// What the display lives on: its two clock sources, the generators behind them, and the power controller that gives the supplies. All of it answers while the
// driver waits, as nothing of it does anything without being asked.
static void originGoesOn();
static struct Origin {
    static constexpr uint64_t kRsc = 0x18920000, kDatabase = 0x81c60000;
    static constexpr uint32_t kMxc = 0x30010, kMmcx = 0x30020, kSource[2] = {0x8164, 0x8378};
    uint32_t level[2] = {9, 9}, taken[2] = {0x100105, 0x100605}, asked = 0, wrong = 0;
    bool silent = false;
    std::mutex lock;

    static void put16(uint8_t *p, uint32_t v) { p[0] = uint8_t(v), p[1] = uint8_t(v >> 8); }
    void start()
    {
        static constexpr uint32_t found[][2] = {{0x8164, 0}, {0x8168, 0x100105}, {0x8378, 0}, {0x837c, 0x100605}, {0x0000, 0xe0000005}, {0x0004, 1}, {0x0018, 0x101},
            {0x0010, 0x480053}, {0x0014, 0x2000}, {0x1000, 0xe0000005}, {0x1004, 1}, {0x1018, 0x101}};        // 532 MHz, as the boot loader leaves it
        for (const auto &f : found) reg(kDispCc, f[0]) = f[1];
        uint8_t *db = reinterpret_cast<uint8_t *>(ml_io_map(kDatabase, 0x20000));
        *reinterpret_cast<uint32_t *>(db + 4) = QCOM_CMD_DB_MAGIC;
        put16(db + 8, 3), put16(db + 10, 0), put16(db + 12, 64), put16(db + 14, 2);
        uint32_t n = 0;
        for (const char *name : {"mxc.lvl", "mmcx.lvl"}) {
            uint8_t *entry = db + 144 + 24 * n, *data = db + 144 + 64 + 32 * n;
            memcpy(entry, name, strlen(name));
            put16(entry + 16, n ? kMmcx & 0xffff : kMxc & 0xffff), put16(entry + 18, 3), put16(entry + 20, 24), put16(entry + 22, 32 * n);
            uint32_t i = 0;
            for (const uint32_t v : {0, 48, 52, 56, 64, 128, 192, 256, 320, 384, 416}) put16(data + 2 * i++, v);
            ++n;
        }
        ml_io_map(kRsc, 0x10000);
        reg(kRsc, 0) = 3u << 16;
        reg(kRsc, 0xd00 + 2 * 672 + qcom_rsc_layout(3u << 16).status) = 1;
        testWhileWaiting = originGoesOn;
    }
    static int behind(uint32_t choice) { const uint32_t from = choice >> 8 & 7; return !from ? 2 : from == 1 ? 0 : 1; }
    static bool gives(int g) { return g == 2 || ((reg(kDispCc, 0x1000 * g) & 1) && (reg(kDispCc, 0x1000 * g + 4) & 1) && (reg(kDispCc, 0x1000 * g + 0x18) & 7)); }
    static bool engines() { return (reg(kDispCc, 0x8010) | reg(kDispCc, 0x8020)) & 1; }
    void goesOn()
    {
        const std::lock_guard guard(lock);
        for (uint32_t i = 0; i < 2; ++i) {
            const uint32_t command = reg(kDispCc, kSource[i]), choice = reg(kDispCc, kSource[i] + 4);
            const bool turns = i || (command & 2) || engines(), latches = turns && (command & 1);
            if (!turnsInto(kDispCc, kSource[i], command, (command & (latches ? 2 : 3)) | (turns ? 0 : 1u << 31)) || !latches) continue;
            if (!gives(behind(taken[i])) || !gives(behind(choice))) ++wrong;                        // both must run for the change
            taken[i] = choice;
        }
        for (uint32_t g = 0; g < 2; ++g) {
            const bool runs = reg(kDispCc, 0x1000 * g + 4) & 1;
            if (runs ? level[0] < 9 || level[1] < 9 : behind(taken[0]) == int(g) || behind(taken[1]) == int(g)) ++wrong;
            const uint32_t mode = reg(kDispCc, 0x1000 * g);
            (void)turnsInto(kDispCc, 0x1000 * g, mode, (mode & 0x7fffffff) | uint32_t(runs) << 31);
        }
        if (engines() && (behind(taken[0]) || !gives(0) || level[0] < 9 || level[1] < 9)) ++wrong;  // the controller at full speed, or not at all
        const QcomRscLayout l = qcom_rsc_layout(3u << 16);
        const uint32_t slot = 0xd00 + 2 * 672;
        const uint32_t control = reg(kRsc, slot + l.control);
        if (!(control >> 24 & 1)) return;
        if (!turnsInto(kRsc, slot + l.control, control, control & ~(1u << 24))) return;             // seen, once
        reg(kRsc, slot + l.cmd_msgid + 12) = silent ? 0 : 1 | 1u << 8 | 1u << 16;
        if (!silent) {
            const uint32_t rail = reg(kRsc, slot + l.cmd_addr) == kMmcx, value = reg(kRsc, slot + l.cmd_data);
            if (sm8750_rpmh_drv2_owner != BALDUR_TURN_DISPLAY || (!rail && reg(kRsc, slot + l.cmd_addr) != kMxc)) ++wrong;
            level[rail] = value;
            if (level[1] > level[0]) ++wrong;                       // the memories' supply is never below the logic's
            ++asked;
        }
    }
    bool sleeps() { return level[0] == 3 && level[1] == 3 && !(reg(kDispCc, 4) & 1) && !(reg(kDispCc, 0x1004) & 1) && !reg(kDispCc, 0x8168) && !reg(kDispCc, 0x837c); }
    bool full() { return level[0] == 9 && level[1] == 9 && gives(0) && gives(1) && reg(kDispCc, 0x8168) == 0x100105 && reg(kDispCc, 0x837c) == 0x100605; }
} origin;
static void originGoesOn() { origin.goesOn(); }

constexpr uint64_t kBoot = 0xfc800000;
constexpr uint32_t kPitch = 7616;
constexpr uint32_t kLoader[kIntfCount] = {0x1a80010, 1441600, 1696, 141616, 1430575, 0, 0, 0x14d0050, 0, 0xee0050, 0, 1441177};
constexpr uint32_t kLoaderLink[kDsiCount] = {0x14e0050, 0xd2e014e, 0xd4701a7, 0x100000, 0x40000};

static struct Controller {
    // How it is to behave.
    uint32_t tooFast = 0;                                           // lines shorter than this many clocks: every frame comes late
    uint32_t lateLine = 0;                                          // or lines of exactly this many
    uint32_t refuses = 0;                                           // takes the registers of lines this long and goes on as before
    bool dead = false;                                              // no frame ends any more
    bool stubborn = false;                                          // its engines go on when they are told to stop
    // What it has seen.
    uint32_t line = 424, period = 1441600;
    uint32_t changes = 0, wrong = 0, shown = 0;
    uint32_t first = ~0u, left = ~0u;                               // the lines before and after the moment a change was handed over, the fewest

    bool off = false;                                               // the display's power, and how often it went
    uint32_t offs = 0;
    void power()                                                    // with it goes everything that was set; the port to the memory stops when it is told
    {
        reg(kPort, 0x20c) = reg(kPort, 0x208) & 1;
        const uint32_t now = reg(kDispCc, 0x9000);
        if ((now & 1) && !off) {
            if (runs(0x8010) || runs(0x8044) || !(reg(kPort, 0x208) & 1)) ++wrong;
            memset(gController, 0, kMdpBytes);
            for (const uint64_t at : {kDsi[0], kDsi[1], kDsiPhy[0], kDsiPhy[1], kPort}) memset(region(at), 0, 0x1000);
            ++offs;
        }
        off = now & 1;
        if (turnsInto(kDispCc, 0x9000, now, (now & 0x7fffffff) | uint32_t(!off) << 31)) reg(kDispCc, 0x9004) = off ? 1u << 15 : 1u << 16;
    }

    void clocks()                                                   // follow their switches; the controller's registers go and come with its own
    {
        power();
        for (const uint32_t clock : kLinkClocks) follow(clock);
        for (const uint32_t clock : kOwnClocks) follow(clock);
        for (uint32_t side = 0; side < 2; ++side) {                 // the transmitters: their reference, and the clock generator in the first one
            reg(kDsiPhy[side], 0x140) = reg(kDsiPhy[side], 0x1ac) & 1;
            reg(kDsiPhy[side], 0x6b0) = !side && (reg(kDsiPhy[side], 0x3c) & 1) && (reg(kDsiPhy[side], 0x24) & 0x60) == 0x60 && reg(kDsiPhy[side], 0x528) == 0xc0;
            if (!sends(side) && runs(side ? 0x804c : 0x8044)) ++wrong;
        }
    }
    static bool sends(uint32_t side) { return reg(kDsiPhy[side], 0x24) == 0x7f && (reg(kDsiPhy[side], 0x14) & 0x20) && (reg(kDsiPhy[0], 0x6b0) & 1); }
    static void follow(uint32_t clock)
    {
        const uint32_t now = reg(kDispCc, clock);
        if ((now & 1) != now >> 31) return;
        if (clock == 0x8010) mprotect(gDriverView, kMdpBytes, now & 1 ? PROT_READ | PROT_WRITE : PROT_NONE);
        (void)turnsInto(kDispCc, clock, now, (now & 1) | (now & 1 ? 0 : 1u << 31));
    }

    void start()
    {
        ml_io_map(kDispCc, 0xc000);
        ml_io_map(kPort, 0x1000);
        reg(kDispCc, 0x9000) = 1u << 31, reg(kDispCc, 0x9004) = 1u << 16;
        origin.start();
        for (const uint32_t clock : kLinkClocks) reg(kDispCc, clock) = 1;
        for (const uint32_t clock : kOwnClocks) reg(kDispCc, clock) = 1;
        for (const uint64_t dsi : kDsi) reg(dsi, 0x04) = 0x1f7;
        for (const uint64_t phy : kDsiPhy) {
            ml_io_map(phy, 0x1000);
            reg(phy, 0x24) = 0x7f, reg(phy, 0x14) = 0x20, reg(phy, 0x1c) = 1, reg(phy, 0x528) = 0xc0, reg(phy, 0x1ac) = 1, reg(phy, 0x3c) = phy == kDsiPhy[0];
        }
        for (const uint32_t engine : kEngine) mdp(engine + 0x26c) = 1;
        for (const uint32_t engine : kEngine) {
            mdp(engine) = 1;
            for (uint32_t i = 0; i < kIntfCount; ++i) mdp(engine + kIntfOffset[i]) = kLoader[i];
        }
        for (const uint64_t dsi : kDsi)
            for (uint32_t i = 0; i < kDsiCount; ++i) reg(dsi, kDsiOffset[i]) = kLoaderLink[i];
        mdp(kCtl + kCtlEngines) = kEngines;
        for (uint32_t half = 0; half < 2; ++half) {
            const uint32_t rec = kFetchers[half].at + kRec0;
            mdp(rec + kAddress) = uint32_t(kBoot) + 952 * 4 * half;
            mdp(rec + kShowing) = uint32_t(kBoot) + 952 * 4 * half;
            mdp(rec + kStride) = kPitch;
        }
        mdp(kCtl + 0x130) = 3;
        pthread_t t;
        pthread_create(&t, nullptr, [](void *c) -> void * { static_cast<Controller *>(c)->run(); return nullptr; }, this);
        pthread_detach(t);
    }
    void run()
    {
        testUrgent();
        uint64_t began = testNow(), looked = began;
        uint32_t flush = 0;
        bool handed = false;
        for (;;) {
            testDue(looked);
            looked = testNow();
            this->clocks();
            if (!mdp(kEngine[0] + 0x26c)) {                         // the engines stand still; what is handed over waits
                if (!mdp(kEngine[0])) {                             // switched on again at the very end of the last picture, they start as well
                    usleep(20);
                    continue;
                }
                began = testNow();
                for (const uint32_t engine : kEngine) mdp(engine + 0x26c) = 1;
            }
            const uint64_t clocks = uint64_t((looked - began) * (kClocks / 1e9));
            // Set by the driver with a read and a write, cleared by the controller: nothing that is set may be lost.
            if (const uint32_t more = __atomic_exchange_n(&mdp(kCtl + kFlush), 0u, __ATOMIC_ACQ_REL)) {
                // A picture handed over at the very end of a frame can set the bit once more, for the registers that are already in use.
                if (more >> 31 && !handed && mdp(kEngine[0] + kIntfOffset[kIntfPeriod]) != period) {
                    handed = true;
                    const uint32_t at = uint32_t(clocks / line), rest = at < period / line ? period / line - at : 0;
                    first = at < first ? at : first, left = rest < left ? rest : left;
                    for (const uint64_t dsi : kDsi) wrong += reg(dsi, kDsiHold) != 0;
                    wrong += mdp(kCtl + kEngineFlush) != kEngines;
                }
                flush |= more;
            }
            if (clocks < period || dead) {
                const uint32_t at = dead ? 77 : uint32_t(clocks / line);
                for (const uint32_t engine : kEngine) mdp(engine + kLine) = at;
                if (flush) __atomic_fetch_or(&mdp(kCtl + kFlush), flush, __ATOMIC_ACQ_REL);         // still to be seen by who asks whether it was taken
                flush = 0;
                usleep(20);
                continue;
            }
            began += uint64_t(period * (1e9 / kClocks));
            if (!mdp(kEngine[0]) && !stubborn) for (const uint32_t engine : kEngine) mdp(engine + 0x26c) = 0;       // told to stop: it does after a whole picture
            if (testNow() - began > 50000000) began = testNow();    // the Mac was busy
            if (flush >> 31) take(), handed = false;
            if (flush & 3) {
                ++shown;
                for (uint32_t half = 0; half < 2; ++half) mdp(kFetchers[half].at + kRec0 + kShowing) = mdp(kFetchers[half].at + kRec0 + kAddress);
            }
            flush = 0;
            for (const uint32_t engine : kEngine) {
                mdp(engine + kLine) = 0;
                mdp(engine + kFrames) = mdp(engine + kFrames) + 1;
            }
            if (mdp(kClear)) {
                mdp(kStatus) = 0;
                mdp(kClear) = 0;
            }
            if (line < tooFast || line == lateLine) mdp(kStatus) = kUnderrun;
        }
    }
    void take()
    {
        const uint32_t clocks = mdp(kEngine[0] + kIntfOffset[kIntfHsync]) >> 16, frame = mdp(kEngine[0] + kIntfOffset[kIntfPeriod]), lines = frame / clocks;
        for (uint32_t i = 0; i < kIntfCount; ++i) wrong += mdp(kEngine[0] + kIntfOffset[i]) != mdp(kEngine[1] + kIntfOffset[i]);
        for (uint32_t i = 0; i < kDsiCount; ++i) wrong += reg(kDsi[0], kDsiOffset[i]) != reg(kDsi[1], kDsiOffset[i]);
        wrong += frame % clocks != 0 || reg(kDsi[0], kDsiOffset[kDsiTotal]) != ((lines - 1) << 16 | (clocks - 1));      // link and engine agree
        wrong += lines > kMostLines || lines < 3098;
        ++changes;
        if (clocks != refuses) line = clocks, period = frame;
    }
    uint32_t milliHertz() const { return uint32_t(uint64_t(kClocks) * 1000 / period); }
} controller;

// The interrupt status is cleared by writing the clear register, which this memory cannot do by itself: done at the next frame, above. A look within the
// same frame would count twice; the driver looks once a frame.

// ---- macOS ----------------------------------------------------------------------------------------------------------------------------

extern "C" uint32_t baldur_scan_modes(uint32_t *hz, uint32_t room);
extern "C" uint32_t baldur_scan_mode(void);
extern "C" bool baldur_scan_choose(uint32_t mode);

static IOService service;
static volatile uint32_t ticksSeen;
static uint64_t tickLast, tickSum, tickCount, tickWorst;
static void onTick(void *)
{
    const uint64_t at = sheng_dpu_vblank_last_abs();
    if (tickLast) tickSum += at - tickLast, ++tickCount, tickWorst = at - tickLast > tickWorst ? at - tickLast : tickWorst;
    tickLast = at;
    ticksSeen = ticksSeen + 1;
}
static void begin(const char *name)
{
    gCase = name;
    mapController();
    for (const uint64_t dsi : kDsi) ml_io_map(dsi, 0x1000);
    ml_io_map(kDispCc, 0xc000);
    controller.start();
    baldur_scan_start(kBoot, kPitch, 3040, &service);
}
static bool near(uint64_t a, uint64_t b, uint32_t percent) { return a * 100 > b * (100 - percent) && a * 100 < b * (100 + percent); }
static bool become(uint32_t hz, uint32_t ms)                        // the controller, within so many milliseconds
{
    for (uint32_t i = 0; i < ms && !near(controller.milliHertz(), hz * 1000, 1); ++i) IOSleep(1);
    return near(controller.milliHertz(), hz * 1000, 1);
}
static void choose(uint32_t mode, uint32_t hz)
{
    const uint64_t start = testNow();
    CHECK(baldur_scan_choose(mode));
    const uint64_t ms = (testNow() - start) / 1000000;
    CHECK(ms < 900);
    CHECK(baldur_scan_mode() == mode && native_legacy_refresh_hz() == hz && near(controller.milliHertz(), hz * 1000, 1));
}

static void single()                                                // without the argument: today's driver
{
    begin("one rate");
    uint32_t hz[4] = {};
    CHECK(baldur_scan_modes(hz, 4) == 1 && hz[0] == 165 && !hz[1] && baldur_scan_mode() == 0 && native_legacy_refresh_hz() == 165);
    CHECK(baldur_scan_choose(0) && !baldur_scan_choose(1) && !baldur_scan_choose(77));
    CHECK(near(controller.milliHertz(), 165000, 1) && controller.changes == 1 && !controller.wrong);
}
static void choices()
{
    arguments["baldur-modes"] = 1;
    begin("four rates");
    uint32_t hz[4] = {};
    CHECK(baldur_scan_modes(hz, 4) == 4 && hz[0] == 165 && hz[1] == 120 && hz[2] == 90 && hz[3] == 60 && baldur_scan_mode() == 0);
    CHECK(baldur_scan_modes(nullptr, 0) == 4 && !baldur_scan_choose(4) && !baldur_scan_choose(255));
    CHECK(!sheng_dpu_vblank_register(onTick, nullptr));
    sheng_dpu_vblank_arm(true);
    // Pictures all the time, as with something moving, each into a buffer that is neither shown nor handed over.
    static volatile bool stop;
    static volatile uint32_t drawn;
    pthread_t artist;
    pthread_create(&artist, nullptr, [](void *) -> void * {
        while (!stop) {
            void *to = baldur_scan_begin();
            CHECK(to);
            drawn = drawn + 1;
            *static_cast<volatile uint32_t *>(to) = drawn;
            IOSleep(5);
            baldur_scan_end(true);
        }
        return nullptr;
    }, nullptr);
    uint32_t before = controller.changes;
    for (const uint32_t mode : {1u, 0u, 2u, 3u, 1u, 2u, 0u, 3u, 0u}) {
        choose(mode, hz[mode]);
        CHECK(controller.changes == ++before);                      // one change, not a series
        IOSleep(60);
        tickLast = tickSum = tickCount = tickWorst = 0;
        const uint32_t frames = mdp(kEngine[0] + kFrames), seen = ticksSeen;
        IOSleep(400);
        const uint32_t due = mdp(kEngine[0] + kFrames) - frames, got = ticksSeen - seen;
        if (verbose) printf("%u Hz: %u frames, %u ticks, %llu ns apart, at most %llu\n", hz[mode], due, got, tickCount ? tickSum / tickCount : 0, tickWorst);
        CHECK(got + 3 >= due && got <= due + 3);                    // the frame clock ticks once a frame, at the new rate
        CHECK(tickCount && near(tickSum / tickCount, 1000000000ull / hz[mode], 4));
        CHECK(baldur_scan_choose(mode) && controller.changes == before);       // the one that is on already
    }
    stop = true;
    pthread_join(artist, nullptr);
    CHECK(gFlips && drawn > 200 && controller.shown > 100);
    CHECK(!controller.wrong && controller.first >= 190 && controller.left > 900);
    CHECK(!gRefused && gAnswered >> 8 == 9);
}
static void slowing()                                               // a chosen rate and the lower ones while nothing moves
{
    arguments["baldur-modes"] = 1;
    begin("while nothing moves");
    const struct {uint32_t mode, hz, slower, slowest;} all[] = {{0, 165, 60, 38}, {1, 120, 60, 30}, {2, 90, 60, 30}, {3, 60, 60, 30}};
    for (const auto &m : all) {
        choose(m.mode, m.hz);
        const uint32_t slowed = gSlowed;
        testSkew += 1000000000;
        IOSleep(400);
        CHECK(near(controller.milliHertz(), m.hz * 1000, 1));       // a second is not long enough
        testSkew += 1500000000;
        CHECK(become(m.slower, 700));
        IOSleep(300);
        CHECK(gLevel == 1 && gSlowed == slowed + (m.slower != m.hz) && native_legacy_refresh_hz() == m.hz);      // macOS is told the chosen one
        testSkew += 29000000000;
        CHECK(become(m.slowest, 700) || near(controller.milliHertz(), m.slowest * 1000, 2));
        IOSleep(100);
        CHECK(gLevel == 2);
        const uint64_t touched = testNow();
        baldur_scan_wake();                                         // a finger
        CHECK(become(m.hz, 200));
        printf("%s: %u Hz again after %llu ms\n", gCase, m.hz, (testNow() - touched) / 1000000);
    }
    // Chosen while it is slowed down: the new rate at once.
    testSkew += 32000000000;
    CHECK(become(30, 700));
    choose(0, 165);
    CHECK(gLevel == 0 && !controller.wrong);
    // The frame clock is wanted: never slower than chosen, however long nothing is drawn.
    choose(2, 90);
    sheng_dpu_vblank_arm(true);
    testSkew += 40000000000;
    IOSleep(700);
    CHECK(near(controller.milliHertz(), 90000, 1) && gLevel == 0);
}
static void refused()                                               // the panel goes on as before, or the controller is too slow for the new rate
{
    arguments["baldur-modes"] = 1;
    begin("rates that do not work");
    choose(1, 120);
    controller.refuses = 616;
    CHECK(!baldur_scan_choose(2) && baldur_scan_mode() == 1 && native_legacy_refresh_hz() == 120 && become(120, 100));
    controller.refuses = 0, controller.lateLine = 616;
    CHECK(!baldur_scan_choose(2) && baldur_scan_mode() == 1 && native_legacy_refresh_hz() == 120 && become(120, 100));
    CHECK(gRefused == 2);
    controller.lateLine = 0;
    choose(2, 90);                                                  // and nothing of it stays
    choose(0, 165);
    // No frame ends any more: an answer all the same.
    controller.dead = true;
    IOSleep(50);
    const uint64_t start = testNow();
    CHECK(!baldur_scan_choose(1) && baldur_scan_mode() == 0 && testNow() - start < 2500000000);
    controller.dead = false;
    IOSleep(1500);
    choose(1, 120);
    // Asked for again and again: after three times the panel is left alone. The other rates still work, and the first one always may be tried.
    controller.refuses = 616;
    for (uint32_t i = 0; i < 3; ++i) CHECK(!baldur_scan_choose(2));
    CHECK(become(120, 100));
    const uint32_t changes = controller.changes;
    const uint64_t again = testNow();
    for (uint32_t i = 0; i < 50; ++i) CHECK(!baldur_scan_choose(2));
    CHECK(testNow() - again < 50000000 && controller.changes == changes && baldur_scan_mode() == 1);
    choose(3, 60);
    choose(0, 165);
    CHECK(!controller.wrong);
}
static void slowStart()                                             // 165 Hz is too fast for this controller: the start finds 154, which is then the first
{
    arguments["baldur-modes"] = 1;
    controller.tooFast = 350;
    begin("165 Hz does not work");
    uint32_t hz[4] = {};
    CHECK(baldur_scan_modes(hz, 4) == 4 && hz[0] == 154 && hz[1] == 120 && hz[3] == 60 && native_legacy_refresh_hz() == 154);
    choose(3, 60);
    choose(0, 154);
}
static void lower()                                                 // baldur-hz=120
{
    arguments["baldur-modes"] = 1, arguments["baldur-hz"] = 120;
    begin("baldur-hz=120");
    uint32_t hz[4] = {};
    CHECK(baldur_scan_modes(hz, 4) == 3 && hz[0] == 120 && hz[1] == 90 && hz[2] == 60 && !baldur_scan_choose(3));
    choose(2, 60);
    choose(0, 120);
}
static void asFound()                                               // baldur-hz=0: the timing belongs to the boot loader
{
    arguments["baldur-modes"] = 1, arguments["baldur-hz"] = 0;
    begin("baldur-hz=0");
    CHECK(baldur_scan_modes(nullptr, 0) == 1 && !baldur_scan_choose(1) && !controller.changes && native_legacy_refresh_hz() == 120);
}
static void unknown()                                               // another boot loader
{
    arguments["baldur-modes"] = 1;
    mapController();
    gCase = "unknown timing";
    for (const uint64_t dsi : kDsi) ml_io_map(dsi, 0x1000);
    controller.start();
    for (const uint32_t engine : kEngine) mdp(engine + kIntfOffset[kIntfPeriod]) += 424;
    baldur_scan_start(kBoot, kPitch, 3040, &service);
    CHECK(baldur_scan_modes(nullptr, 0) == 1 && !baldur_scan_choose(1) && baldur_scan_choose(0) && !controller.changes && native_legacy_refresh_hz() == 120);
    testSkew += 40000000000;
    IOSleep(600);
    CHECK(!controller.changes);
}
static void crowd()                                                 // several programs at once: one after the other, and the last answer is true
{
    arguments["baldur-modes"] = 1;
    begin("several at once");
    pthread_t t[4];
    for (uintptr_t i = 0; i < 4; ++i)
        pthread_create(&t[i], nullptr, [](void *p) -> void * { for (int n = 0; n < 2; ++n) CHECK(baldur_scan_choose(uint32_t(uintptr_t(p)) + n & 3)); return nullptr; }, reinterpret_cast<void *>(i));
    for (pthread_t &one : t) pthread_join(one, nullptr);
    const uint32_t hz[] = {165, 120, 90, 60};
    CHECK(native_legacy_refresh_hz() == hz[baldur_scan_mode()] && become(hz[baldur_scan_mode()], 100) && !controller.wrong && !gRefused);
}
static volatile uint32_t gShows, gShowsWrong, gTouchRests, gTouchWrong;
extern "C" void baldur_touch_rest(bool on)                          // it is told while there are pictures, both times
{
    if (!mdp(kEngine[0]) || !mdp(kEngine[0] + 0x26c) || on == (gTouchRests & 1)) gTouchWrong = gTouchWrong + 1;
    gTouchRests = gTouchRests + 1;
}
extern "C" void baldur_screen_shows()                               // the light goes on: pictures have to come by then
{
    const uint32_t frames = mdp(kEngine[0] + kFrames);
    IOSleep(80);
    if (mdp(kEngine[0] + kFrames) == frames || !gFlips) gShowsWrong = gShowsWrong + 1;
    gShows = gShows + 1;
}
static bool within(uint32_t ms, bool (*so)())
{
    for (uint32_t i = 0; i < ms && !so(); ++i) IOSleep(1);
    return so();
}
static void sleeping()                                              // the panel's sleep, with macOS drawing on, asking and changing things all the time
{
    arguments["baldur-modes"] = 1, arguments["baldur-panelsleep"] = 5, arguments["baldur-night"] = 2;
    begin("asleep");
    CHECK(gFlips && gHardware.word && gDepth == 5 && origin.full() && origin.asked == 2);
    CHECK(!sheng_dpu_vblank_register(onTick, nullptr));
    sheng_dpu_vblank_arm(true);
    static volatile bool stop;
    static volatile uint32_t drawn;
    pthread_t artist;
    pthread_create(&artist, nullptr, [](void *) -> void * {
        while (!stop) {
            CHECK(baldur_scan_begin());
            IOSleep(3);
            baldur_scan_end(true);
            (void)baldur_scan_picture();
            baldur_scan_wait();
            (void)baldur_panel_white(drawn & 1);
            drawn = drawn + 1;
        }
        return nullptr;
    }, nullptr);
    IOSleep(300);
    // Dark for a moment only: nothing happens, and it is lit at once.
    CHECK(baldur_panel_lit(false));
    IOSleep(400);
    CHECK(mdp(kEngine[0]) && baldur_panel_lit(true) && !gShows);
    for (uint32_t round = 0; round < 6; ++round) {
        (void)baldur_panel_lit(false);
        testSkew += 2100000000;
        CHECK(within(1500, [] { return !runs(0x8010); }));
        CHECK(!mdp(kEngine[0]) && !mdp(kEngine[1]) && !runs(0x8044) && !runs(0x8020) && gAsleep);
        CHECK(within(100, [] { return !reg(kDsiPhy[0], 0x24) && !reg(kDsiPhy[1], 0x24) && !reg(kDsiPhy[0], 0x3c); }));
        CHECK(within(100, [] { return origin.sleeps(); }));
        const uint32_t before = drawn, ticked = ticksSeen;
        IOSleep(150 + 40 * round);
        CHECK(drawn > before + 5 && ticksSeen > ticked + 5);        // macOS notices nothing: neither its pictures nor its frame clock stand still
        if (round & 1) {                                            // a monitor comes and goes
            baldur_controller_use(true);
            CHECK(runs(0x8010) && !runs(0x8044) && !mdp(kEngine[0]) && origin.full());
            IOSleep(30);
            baldur_controller_use(false);
            uint32_t depth = 2;
            CHECK(baldur_panel_depth(&depth, true) && (depth = 5, baldur_panel_depth(&depth, true)));       // looks again
            CHECK(within(500, [] { return !runs(0x8010) && origin.sleeps(); }));
        }
        const uint32_t shows = gShows;
        const uint64_t from = testNow();
        CHECK(!baldur_panel_lit(true));
        CHECK(within(1500, [] { return !gAsleep && mdp(kEngine[0] + 0x26c) != 0; }));
        const uint64_t awake = (testNow() - from) / 1000000;
        for (uint32_t i = 0; i < 500 && gShows == shows; ++i) IOSleep(1);
        if (verbose) printf("round %u: awake after %llu ms, light %u times, %u times too early\n", round, awake, gShows - shows, gShowsWrong);
        CHECK(gShows == shows + 1 && !gShowsWrong && awake < 400);
        if (round == 5) printf("%s: pictures again after %llu ms\n", gCase, awake);
        CHECK(within(700, [] { return near(controller.milliHertz(), 165000, 1); }));
    }
    CHECK(gSleep.sleeps == 6 && !gSleep.failures && !controller.wrong && !origin.wrong && origin.full() && gTouchRests == 12 && !gTouchWrong);
    choose(1, 120);
    // Dark and lit in quick turns, also while it is still going down.
    for (uint32_t i = 0; i < 12; ++i) {
        (void)baldur_panel_lit(false);
        testSkew += 2100000000;
        thread_wakeup(&gLastUse);
        IOSleep(37 * i % 230);
        (void)baldur_panel_lit(true);
        IOSleep(61 * i % 170);
    }
    CHECK(within(2000, [] { return !gAsleep && mdp(kEngine[0]) && runs(0x8010); }));
    const uint32_t before = drawn;
    IOSleep(400);
    CHECK(drawn > before + 5 && gFlips && !gSleep.failures && !gShowsWrong && !origin.wrong && origin.full());
    stop = true;
    pthread_join(artist, nullptr);
    // One picture and another white while it sleeps: both are there when it wakes up, although nothing comes after them.
    for (uint32_t i = 0; i < 3; ++i) {
        (void)baldur_panel_white(!(i & 1));
        (void)baldur_panel_lit(false);
        testSkew += 2100000000;
        CHECK(within(1500, [] { return !runs(0x8010); }));
        CHECK(baldur_scan_begin());
        const uint32_t newest = baldur_scan_address();
        baldur_scan_end(true);
        (void)baldur_panel_white(i & 1);
        const uint32_t shows = gShows;
        CHECK(!baldur_panel_lit(true));
        for (uint32_t n = 0; n < 1000 && gShows == shows; ++n) IOSleep(1);
        CHECK(newest && mdp(kFetchers[0].at + kRec0 + kShowing) == newest && mdp(kFetchers[1].at + kRec0 + kShowing) == newest + 952 * 4);
        if (gWhiteOk) CHECK((get(kDspp[0] + kPcc) & 1) == (i & 1) && !(get(gFlushAt) & kColourFlush));
        CHECK(!(gTouchRests & 1) && !gTouchWrong);
    }
}

static void powerless()                                             // the display's whole power off and on: pictures as before, although it forgot everything
{
    arguments["baldur-modes"] = 1, arguments["baldur-panelsleep"] = 5, arguments["baldur-night"] = 2;
    begin("powerless");
    uint32_t depth = kDomain;
    CHECK(baldur_panel_depth(&depth, true) && gDepth == kDomain && !gHardware.kept);
    for (uint32_t round = 0; round < 4; ++round) {
        (void)baldur_panel_white(round & 1);
        (void)baldur_panel_lit(false);
        testSkew += 2100000000;
        CHECK(within(1500, [] { return controller.off && gSleep.depth == kDomain; }) && controller.offs == round + (round == 3) + 1);
        CHECK(!runs(0x8010) && origin.sleeps() && !mdp(kEngine[0] + kIntfOffset[kIntfPeriod]));
        if (round == 2) {                                           // a monitor comes and goes meanwhile
            baldur_controller_use(true);
            CHECK(!controller.off && runs(0x8010) && !runs(0x8044) && !mdp(kEngine[0]) && mdp(kEngine[0] + kIntfOffset[kIntfPeriod]) && !(reg(kPort, 0x208) & 1));
            baldur_controller_use(false);
            CHECK(baldur_panel_depth(&depth, true) && within(500, [] { return controller.off && gSleep.depth == kDomain; }));
        }
        CHECK(baldur_scan_begin());
        const uint32_t newest = baldur_scan_address(), shows = gShows;
        baldur_scan_end(true);
        CHECK(!baldur_panel_lit(true));
        for (uint32_t n = 0; n < 1000 && gShows == shows; ++n) IOSleep(1);
        CHECK(gShows == shows + 1 && !controller.off && !gSleep.depth && gSleep.power().lost && !gSleep.power().stubborn && !gSleep.power().others);
        CHECK(within(700, [] { return near(controller.milliHertz(), 165000, 1); }) && mdp(kCtl + kCtlEngines) == kEngines);
        CHECK(newest && mdp(kFetchers[0].at + kRec0 + kShowing) == newest && mdp(kFetchers[1].at + kRec0 + kShowing) == newest + 952 * 4);
        if (gWhiteOk) CHECK((get(kDspp[0] + kPcc) & 1) == (round & 1));
        IOSleep(600);
        CHECK(!gShowsWrong && !gTouchWrong);
    }
    CHECK(!gSleep.failures && !controller.wrong && !origin.wrong && origin.full());
}

static void restless()                                              // it does not fall asleep, and a rate chosen while it does
{
    arguments["baldur-modes"] = 1, arguments["baldur-panelsleep"] = 5;
    begin("restless");
    const auto dark = [] { (void)baldur_panel_lit(false), testSkew += 2100000000, thread_wakeup(&gLastUse); };
    // Lit while it is on its way down, which then fails: whoever lit it was told to wait for the light.
    controller.stubborn = true;
    for (uint32_t i = 0; i < 2; ++i) {
        const uint32_t shows = gShows, failures = gSleep.failures;
        dark();
        CHECK(within(1000, [] { return gAsleep != 0; }) && !baldur_panel_lit(true));
        for (uint32_t n = 0; n < 2000 && gShows == shows; ++n) IOSleep(1);
        CHECK(gShows > shows && !gShowsWrong && !gAsleep && gSleep.failures > failures && baldur_panel_lit(true));
    }
    // Three times in one dark spell, then it stays on; the next spell is another matter.
    const uint32_t before = gSleep.failures;
    dark();
    CHECK(within(4000, [] { return gTriesDown == 3; }));
    IOSleep(800);
    CHECK(gSleep.failures == before + 3 && !gAsleep && baldur_panel_lit(true));
    controller.stubborn = false;
    IOSleep(300);
    dark();
    CHECK(within(1500, [] { return !runs(0x8010); }));
    // Another rate, chosen while the panel sleeps (by a window server that has just started): taken at once, and it wakes up with it.
    const auto awake = [] {
        const uint32_t shows = gShows;
        CHECK(!baldur_panel_lit(true));
        for (uint32_t n = 0; n < 2000 && gShows == shows; ++n) IOSleep(1);
        CHECK(gShows == shows + 1);
    };
    const uint64_t from = testNow();
    CHECK(baldur_scan_choose(1) && testNow() - from < 500000000 && baldur_scan_mode() == 1 && native_legacy_refresh_hz() == 120);
    CHECK(baldur_scan_choose(2) && baldur_scan_choose(1) && gAsleep);           // the last word counts
    awake();
    CHECK(within(1000, [] { return gAnswered == gAsked; }) && become(120, 500) && baldur_scan_mode() == 1 && !gRefused);
    // One that turns out not to run when the panel is awake: the old one again, and whoever asks is told that.
    dark();
    CHECK(within(1500, [] { return !runs(0x8010); }));
    controller.refuses = 616;
    CHECK(baldur_scan_choose(2) && baldur_scan_mode() == 2 && native_legacy_refresh_hz() == 90);
    awake();
    CHECK(within(2500, [] { return gAnswered == gAsked; }) && gRefused == 1 && baldur_scan_mode() == 1 && native_legacy_refresh_hz() == 120 && become(120, 500));
    controller.refuses = 0;
    // Chosen while it is falling asleep: no matter which of the two is first, it is taken, and at once.
    for (uint32_t i = 0; i < 8; ++i) {
        const uint32_t mode = i & 1 ? 1 : 3;
        dark();
        IOSleep(7 * i);
        const uint64_t start = testNow();
        CHECK(baldur_scan_choose(mode) && baldur_scan_mode() == mode && testNow() - start < 900000000);
        CHECK(within(3000, [] { return !runs(0x8010); }));
        awake();
        CHECK(within(1000, [] { return gAnswered == gAsked; }) && become(mode == 1 ? 120 : 60, 500));
    }
    choose(1, 120);
}

// ---- the apps SMMU at the panel's start ------------------------------------------------------------------------------------------------------
// The display's stream 0x800 in entry 2 (match 0x80020800). As the boot loader leaves it: routed to bank 2 with translation off. Once the monitor was
// plugged with baldur-dp-direct: routed to bank 77, on (control 0x127 as this SMMU keeps it), with the DisplayPort driver's table (log 195); the monitor
// can be plugged before this start (log 162: the monitor up at 123.7 s, the panel at 126.1 s; a monitor attached at boot), so that is what a start sees.
constexpr uint32_t kSmmuPage = 0x1000, kFirstBank = 128;
static uint64_t smmuBank(uint32_t bank) { return kSmmu + uint64_t(kFirstBank + bank) * kSmmuPage; }
static void smmuAsFound(uint32_t bank, uint32_t control)
{
    ml_io_map(kSmmu, kSmmuPage);
    ml_io_map(kSmmu + kSmmuPage, kSmmuPage);
    ml_io_map(smmuBank(bank), kSmmuPage);
    reg(kSmmu, 0x20) = 0xf800067a, reg(kSmmu, 0x24) = 0x60000051;   // 122 entries, 81 banks of 4 KiB pages from page 128
    reg(kSmmu, 0x800 + 4 * 2) = 0x80020800, reg(kSmmu, 0xc00 + 4 * 2) = bank;
    reg(smmuBank(bank), 0) = control;
    reg(smmuBank(bank), 0x58) = 0x400;
}
static uint64_t *tableWords;
static void smmuTranslating(uint64_t tablePa, uint32_t tcr = 0x803520, bool wide = true, uint32_t cbar = 0x1f000)
{
    smmuAsFound(77, 0x127);
    reg(kSmmu + kSmmuPage, 4 * 77) = cbar;
    reg(kSmmu + kSmmuPage, 0x800 + 4 * 77) = wide;
    reg(smmuBank(77), 0x30) = tcr, reg(smmuBank(77), 0x34) = 0x38002;
    reg(smmuBank(77), 0x20) = uint32_t(tablePa), reg(smmuBank(77), 0x24) = uint32_t(tablePa >> 32) | 78u << 16;
    reg(smmuBank(77), 0x38) = 0x44;
    setRegion(tablePa, reinterpret_cast<uint8_t *>(tableWords));    // what the driver maps at the table's address
}
static uint64_t *directTable()                                      // the DisplayPort driver's table, built as on the tablet, one window in use
{
    using namespace baldur_dp_direct;
    void *memory = nullptr;
    CHECK(!posix_memalign(&memory, kPage, uint64_t(kTablePages) * kPage));
    Table t = {static_cast<uint64_t *>(memory), 0x8ea0cb000ull};
    t.build();
    uint64_t pages[8100];
    for (unsigned i = 0; i < 8100; ++i) pages[i] = 0x8c1234000ull + uint64_t(i) * kPage;
    CHECK(t.fill(0, pages, 8100) && t.walk(0xfc800000u) == 0xfc800000u && t.walk(0x40000000u) == 0x8c1234000ull);
    return t.word;
}
static void asBooted()                                              // the boot loader's SMMU: three buffers, as always
{
    smmuAsFound(2, 0xe0);
    begin("the SMMU as the boot loader leaves it");
    CHECK(gFlips && baldur_scan_modes(nullptr, 0) == 1 && baldur_scan_choose(0) && !controller.wrong);
}
static void monitorFirst()                                          // the monitor plugged before the panel's start: the display's own bank is accepted
{
    tableWords = directTable();
    smmuTranslating(0x8ea0cb000ull);
    begin("the monitor's stream translating at the start");
    CHECK(gFlips && baldur_scan_modes(nullptr, 0) == 1 && baldur_scan_choose(0) && !controller.wrong);
}
static void otherTable()                                            // a translating bank whose table is not the display driver's: one buffer, as before
{
    using namespace baldur_dp_direct;
    tableWords = directTable();
    tableWords[3] = (0x8c0000000ull | kBits | 1);                   // 0xc0000000 mapped elsewhere: the panel's buffer would not reach itself
    smmuTranslating(0x8ea0cb000ull);
    begin("a translating bank with another table");
    CHECK(!gFlips && baldur_scan_modes(nullptr, 0) == 1 && baldur_scan_choose(0) && !controller.wrong);
    const auto fine = [] { return oneToOneBelow4G(reinterpret_cast<volatile uint8_t *>(region(smmuBank(77))), kSmmuPage, 77); };
    tableWords = directTable();
    smmuTranslating(0x8ea0cb000ull);
    CHECK(fine());
    smmuTranslating(0x8ea0cb000ull, 0x803520, false);               // 32-bit table registers: not read as a 64-bit table
    CHECK(!fine());
    smmuTranslating(0x8ea0cb000ull, 0x803520, true, 0x1f000 & ~(3u << 16));   // a stage-2 bank: its table means something else
    CHECK(!fine());
    smmuTranslating(0x8ea0cb000ull, 0x803520, true, 0x1f000 | 3u << 16);      // stage 1 followed by stage 2: the output is not the physical address
    CHECK(!fine());
    smmuTranslating(0x8ea0cb000ull, 0x803521);                      // T0SZ 33: 0x80000000 is out of the table's reach
    CHECK(!fine());
    smmuTranslating(0x8ea0cb000ull, 0x803518);                      // T0SZ 24: a five-level layout, not the display driver's
    CHECK(!fine());
    smmuTranslating(0x8ea0cb000ull, 0x8035a0);                      // EPD0: the table is not walked
    CHECK(!fine());
    smmuTranslating(0x8ea0cb000ull, 0x807520);                      // a 16 KiB granule
    CHECK(!fine());
    smmuTranslating(0x8ea0cb010ull);                                // a table address that is not aligned for four entries
    CHECK(!fine());
    for (const uint64_t word : {0xc0000000ull | 3, 0ull, (0xc0000000ull | kBits | 1) & ~(1ull << 10), (0xc0000000ull | kBits | 1) & ~(1ull << 6)}) {
        tableWords = directTable();                                 // a table descriptor at an identity-looking address; nothing; no access flag; no read for all
        tableWords[3] = word;
        smmuTranslating(0x8ea0cb000ull);
        CHECK(!fine());
    }
    tableWords = directTable();
    tableWords[2] = 0;                                              // the first gigabyte's block gone, the second intact
    smmuTranslating(0x8ea0cb000ull);
    CHECK(!fine());
    tableWords = directTable();
    smmuTranslating(0x8ea0cb000ull);
    CHECK(fine());
}

int main(int count, char **)
{
    verbose = count > 1;
    void (*const all[])() = {single, choices, slowing, refused, slowStart, lower, asFound, unknown, crowd, sleeping, powerless, restless, asBooted, monitorFirst, otherTable};
    bool good = true;
    for (void (*one)() : all) {
        int result = 2;
        for (int tries = 0; result == 2 && tries < 10; ++tries) {
            fflush(stdout);
            const pid_t child = fork();
            if (!child) {
                one();
                printf("%s: passed, %lu checks\n", gCase, checks);
                fflush(stdout);
                _exit(0);
            }
            int status = 0;
            waitpid(child, &status, 0);
            result = WIFEXITED(status) ? WEXITSTATUS(status) : 1;
        }
        good = good && !result;
    }
    puts(good ? "all passed" : "FAILED");
    return !good;
}

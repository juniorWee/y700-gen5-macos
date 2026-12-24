// SPDX-License-Identifier: BSD-2-Clause-Patent
// PanelTurn.cpp itself, with threads, a panel of three buffers and a GPU made up for it: whatever way a picture takes, and whatever the GPU does
// wrong, the buffer that is handed to the panel holds the picture. Every scenario runs in a process of its own.
//   xcrun clang++ -std=c++20 -O2 -Wall -Wextra -Ipackage/BaldurGopDisplay/tests/stub package/BaldurGopDisplay/tests/panel_turn_ways.cpp -o /tmp/ways && /tmp/ways
#include <algorithm>
#include <sys/wait.h>
#include <unistd.h>
#include <atomic>
#include <condition_variable>
#include <cstdarg>
#include <cstring>
#include <map>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>
#include "../PanelTurn.cpp"
#include "../PanelScan.h"
extern "C" void baldur_lab_film(const void *, uint64_t, uint32_t, uint32_t) {}     // the recorder, not under test

#define CHECK(ok) do { if (!(ok)) { printf("  FAILED line %d: %s\n", __LINE__, #ok); fflush(stdout); _exit(1); } } while (0)

static std::map<std::string, uint32_t> gArguments;
static std::mutex gLogLock;
static std::string gLog;
extern "C" int PE_parse_boot_argn(const char *name, void *out, int)
{
    const auto at = gArguments.find(name);
    if (at != gArguments.end()) memcpy(out, &at->second, 4);
    return at != gArguments.end();
}
extern "C" void testLog(const char *format, ...)
{
    char line[600];
    va_list a;
    va_start(a, format);
    vsnprintf(line, sizeof line, format, a);
    va_end(a);
    const std::lock_guard<std::mutex> hold(gLogLock);
    gLog += line;
}
static bool said(const char *what) { const std::lock_guard<std::mutex> hold(gLogLock); return gLog.find(what) != std::string::npos; }
extern "C" void flush_dcache64(uint64_t, unsigned, int) {}
extern "C" unsigned native_legacy_refresh_hz(void) { return 165; }
extern "C" bool baldur_screen_lit(void) { return true; }
static uint32_t gPaced, gPacedApart;
extern "C" void baldur_pace_picture(uint64_t swapped, uint64_t shown, bool apart) { CHECK(shown >= swapped); ++gPaced, gPacedApart += apart; }

// ---- the display's work loop, as far as baldur-turn-async needs it: what ends a picture waits for whoever is on it ----
static std::mutex gLoop;
static std::condition_variable gLoopFree;
static OSObject gDisplay, gFrom, gTo;
static const void *gEndedRequest;
static bool gEndedDrawn;
static void ended(OSObject *display, const void *request, bool drawn)
{
    const std::lock_guard<std::mutex> hold(gLoop);
    CHECK(display == &gDisplay && request && !gEndedRequest && gDisplay.held == 2 && gFrom.held == 2 && gTo.held == 2);
    gEndedRequest = request, gEndedDrawn = drawn;
    gLoopFree.notify_all();
}

// ---- the panel ----
constexpr uint32_t kW = 640, kH = 400, kStride = kH * 4;            // of the picture; the panel's lines are exactly as long as it is high
static uint8_t *gBuffers[3];
static baldur_panel::Rotation gRotation;
static uint32_t gDrawingInto = 3, gHandedOver = 3, gBegun, gEnded;
static std::atomic<bool> gFlipping{true};
static uint64_t gHandedAt;
static bool takenNow() { return mach_absolute_time() - gHandedAt > 2000000; }
extern "C" void *baldur_scan_begin(void)
{
    if (!gFlipping) return nullptr;
    do gRotation.settle(takenNow()); while (gRotation.full() && !usleep(200));
    gDrawingInto = gRotation.spare();
    CHECK(gDrawingInto != gRotation.held);
    ++gBegun;
    return gBuffers[gDrawingInto];
}
extern "C" void baldur_scan_end(bool drawn)
{
    if (!gFlipping || gDrawingInto == 3) return;
    const uint32_t b = gDrawingInto;
    gDrawingInto = 3;
    ++gEnded;
    if (!drawn) return;
    gRotation.hand(b, takenNow());
    gHandedOver = b, gHandedAt = mach_absolute_time();
}
extern "C" void baldur_scan_hold(bool on)
{
    CHECK(on ? gDrawingInto != 3 : gRotation.held != 3);
    gRotation.held = on ? gDrawingInto : 3;
    if (on) gDrawingInto = 3;
}
extern "C" uint32_t baldur_scan_address(void) { return gFlipping && gDrawingInto != 3 ? 0xba000000u + (gDrawingInto << 25) : 0; }
extern "C" const volatile void *baldur_scan_picture(void) { return gHandedOver == 3 ? gBuffers[0] : gBuffers[gHandedOver]; }
extern "C" void baldur_scan_wait(void) { while (!takenNow()) usleep(100); }

// ---- the GPU: one job at a time, after the picture's own ----
enum Kind {Good, Late, Lost, Wrong, Reversed, Refuses, Busy, LateOnce};
static Kind gKind;
static std::mutex gGpuLock;
static struct {bool active, lost; baldur_turn::Job job; uint64_t end;} gGpuJob;
static uint32_t gGpuJobs;
static std::atomic<uint64_t> gDrawnAt{0};                           // when the picture itself is complete
static std::thread *gGpuThread;
static void gpuThread()
{
    for (;;) {
        usleep(50);
        const std::lock_guard<std::mutex> hold(gGpuLock);
        if (!gGpuJob.active || gGpuJob.lost || mach_absolute_time() < gGpuJob.end || mach_absolute_time() < gDrawnAt) continue;
        for (uint32_t b = 0; b < baldur_turn::bands(gGpuJob.job); ++b) baldur_turn::band(gGpuJob.job, b);
        if (gKind == Wrong && gGpuJobs > 5) memset(gGpuJob.job.panel + kStride * 100, 0x55, kStride * 200);
        gGpuJob.active = false;
    }
}
extern "C" int baldur_gputurn_submit(void *memory, uint64_t offset, uint64_t stride, uint32_t w, uint32_t h, uint32_t turn, uint64_t panel, uint32_t panelStride, uint32_t)
{
    static uint32_t asked;
    ++asked;
    CHECK(panelStride == kStride && w == kW && h == kH && (turn == 90 || turn == 270) && stride == kW * 4);
    if (gKind == Refuses) return -1;
    if (gKind == Busy && asked % 3) return 1;
    const std::lock_guard<std::mutex> hold(gGpuLock);
    CHECK(!gGpuJob.active);
    ++gGpuJobs;
    const uint64_t late = gKind == Late || (gKind == LateOnce && gGpuJobs == 20) ? 30000000 : 300000;
    gGpuJob = {true, gKind == Lost && gGpuJobs == 9, {static_cast<uint8_t *>(memory) + offset, stride, gBuffers[(panel - 0xba000000u) >> 25], panelStride, w, h,
               gKind == Reversed ? 360 - turn : turn, false}, mach_absolute_time() + late};
    return 0;
}
extern "C" int baldur_gputurn_state(uint32_t *a, uint32_t *b)
{
    const std::lock_guard<std::mutex> hold(gGpuLock);
    if (a) *a = 400;
    if (b) *b = 600;
    if (gGpuJob.active && gGpuJob.lost) return gGpuJob.active = false, -1;
    return !gGpuJob.active;
}
extern "C" int baldur_gputurn_wait(uint32_t us)
{
    const uint64_t end = mach_absolute_time() + us * 1000ull;
    for (;;) {
        const int s = baldur_gputurn_state(nullptr, nullptr);
        if (s || mach_absolute_time() > end) return s;
        usleep(100);
    }
}

// ---- macOS ----
struct World {
    std::mt19937 rng{7};
    std::vector<uint32_t> surface[3];
    uint32_t swap = 0;
    World()
    {
        for (auto &b : gBuffers) b = static_cast<uint8_t *>(IOMallocAligned(kStride * kW, 4096)), memset(b, 0x11, kStride * kW);
        for (auto &s : surface) { s.resize(kW * kH); for (uint32_t &p : s) p = rng(); }
        gGpuThread = new std::thread(gpuThread);
    }
    void paint(std::vector<uint32_t> &s)
    {
        // After the picture before, or as it was two pictures ago: what blinks comes back to what some buffer still holds.
        const auto &before = surface[(&s - surface + (rng() % 3 ? 2 : 1)) % 3];
        std::copy(before.begin(), before.end(), s.begin());         // in place: a late GPU may still read it, and the driver keeps the memory for it
        const uint32_t n = rng() % 20 == 0 ? kW * kH : rng() % 4000, at = rng() % (kW * kH);
        for (uint32_t i = 0; i < n; ++i) s[(at + i) % (kW * kH)] = n == kW * kH ? rng() : 0xff00ff00 + swap;
    }
    // The buffer handed over last holds this picture under the turn that is in force; the other thread is kept out meanwhile.
    void check(const std::vector<uint32_t> &s)
    {
        IOLockLock(gFrame);
        static std::vector<uint8_t> want(kStride * kW);
        const baldur_turn::Job job = {reinterpret_cast<const uint8_t *>(s.data()), kW * 4, want.data(), kStride, kW, kH, baldur_panel_turn(), false};
        for (uint32_t b = 0; b < baldur_turn::bands(job); ++b) baldur_turn::band(job, b);
        const uint8_t *shown = gFlipping ? gBuffers[gHandedOver] : gBuffers[0];
        CHECK(!memcmp(shown, want.data(), want.size()));
        CHECK(gDrawingInto == 3 || gByGpu.pending);
        IOLockUnlock(gFrame);
    }
    // One swap, as NativeLegacyDisplay.cpp's kickOnce() goes about it. abandon: macOS takes it back while the GPU draws.
    void frame(bool abandon = false, bool canvas = false)
    {
        auto &s = surface[swap % 3];
        paint(s);
        ++swap;
        const uint64_t swapped = mach_absolute_time();
        gDrawnAt = swapped + 200000;
        const void *request = &surface[swap % 2];                  // requests come back at the same address
        if (!canvas) for (int i = 0; i < 3; ++i) baldur_panel_turn_ahead(request, swapped, s.data(), 0, kW * 4, kW, kH, true, false);
        if (abandon) return;
        while (mach_absolute_time() < gDrawnAt) usleep(50);
        std::unique_lock<std::mutex> loop(gLoop);
        gEndedRequest = nullptr;
        while (gFrom.held != 1 || gTo.held != 1 || gDisplay.held != 1) loop.unlock(), usleep(10), loop.lock();       // of the picture before
        if (!canvas && baldur_panel_turn_later(ended, &gDisplay, request, &gTo, gBuffers[0], kStride * kW, kStride, &gFrom, s.data(), kW * kH * 4, kW * 4, kW, kH)) {
            CHECK(gAsync == 2 || !baldur_panel_turn_later(ended, &gDisplay, request, &gTo, gBuffers[0], kStride * kW, kStride, &gFrom, s.data(), kW * kH * 4, kW * 4, kW, kH) ||
                  !"two at a time");
            gLoopFree.wait(loop, [] { return gEndedRequest != nullptr; });
            CHECK(gEndedRequest == request && gEndedDrawn);
        } else {
            CHECK(baldur_panel_turn_copy(gBuffers[0], kStride * kW, kStride, s.data(), kW * kH * 4, kW * 4, kW, kH, !canvas));
        }
        check(s);
    }
};

struct Scenario {
    const char *name;
    std::map<std::string, uint32_t> arguments;
    Kind kind;
    void (*run)(World &);
};
static void many(World &w) { for (int i = 0; i < 400; ++i) w.frame(i % 37 == 5, i % 41 == 7); }
static void turning(World &w)
{
    std::atomic<bool> stop{false};
    std::thread other([&] { for (uint32_t i = 0; !stop; ++i) usleep(30000), baldur_panel_turn_request(0, false), i % 3 == 0 ? baldur_panel_turn_forget() : void(); });
    many(w);
    stop = true;
    other.join();
    CHECK(said("turned by 270") && said("turned by 90"));
}
static const Scenario kScenarios[] = {
    {"as today", {}, Good, [](World &w) { many(w); CHECK(!gGpuJobs && !gKnown && !gCount.compared); }},
    {"turned over while drawing", {}, Good, turning},
    {"a thread of its own", {{"baldur-turn-async", 1}}, Good, [](World &w) { many(w); CHECK(gPacedApart > 370 && gPaced > gPacedApart && !gGpuJobs); }},
    {"a thread of its own, turned over", {{"baldur-turn-async", 1}}, Good, [](World &w) { turning(w); CHECK(gPacedApart > 370); }},
    {"a thread of its own, now and then", {{"baldur-turn-async", 2}}, Good, [](World &w) { many(w), many(w); CHECK(gPacedApart == 512); }},
    {"a thread of its own, changed tiles", {{"baldur-turn-async", 1}, {"baldur-turn-diff", 1}}, Good, [](World &w) { turning(w); CHECK(!gWrong && gCount.compared); }},
    {"a thread of its own, GPU ahead", {{"baldur-turn-async", 1}, {"baldur-gpu-turn", 2}}, Good, [](World &w) { turning(w); CHECK(gGpuPictures > 200 && !gGpuOff); }},
    {"changed tiles", {{"baldur-turn-diff", 1}}, Good, [](World &w) { many(w); CHECK(!gWrong && gCount.compared > 20000 && gCount.written < gCount.compared); }},
    {"changed tiles, turned over", {{"baldur-turn-diff", 1}}, Good, [](World &w) { turning(w); CHECK(!gWrong); }},
    {"changed tiles, one buffer", {{"baldur-turn-diff", 1}}, Good, [](World &w) { gFlipping = false; many(w); CHECK(!gCount.compared); }},
    {"changed tiles, somebody else draws", {{"baldur-turn-diff", 1}}, Good, [](World &w) {
        for (int i = 0; i < 30; ++i) w.frame();
        gTiles.rest = 0;
        for (int i = 0; i < 4; ++i) w.frame();
        for (int i = 0; i < 9 && gCompare; ++i) {
            for (int k = 0; k < 6; ++k) gTiles.rest = 0, w.frame();
            for (auto &b : gBuffers) memset(b, 0, kStride * kW);
            gTiles.rest = 0;
            w.frame();
        }
        CHECK(said("changed by itself")); }},
    {"GPU, waited for", {{"baldur-gpu-turn", 1}}, Good, [](World &w) { many(w); CHECK(gGpuPictures > 300 && !gGpuOff && !gGpuLate); }},
    {"GPU ahead", {{"baldur-gpu-turn", 2}}, Good, [](World &w) { many(w); CHECK(gGpuPictures > 300 && !gGpuOff && !gGpuLate); }},
    {"GPU ahead, turned over", {{"baldur-gpu-turn", 6}}, Good, [](World &w) { turning(w); CHECK(gGpuPictures > 200 && !gGpuOff); }},
    {"GPU and changed tiles", {{"baldur-gpu-turn", 2}, {"baldur-turn-diff", 1}}, Busy, [](World &w) { turning(w); CHECK(gGpuPictures > 60 && gCount.busy > 60 && gCount.compared && !gWrong); }},
    {"GPU always late", {{"baldur-gpu-turn", 1}}, Late, [](World &w) { many(w); CHECK(gGpuOff && gGpuLate == 3 && said("too late")); }},
    {"GPU ahead, late once", {{"baldur-gpu-turn", 2}}, LateOnce, [](World &w) { for (int i = 0; i < 200; ++i) w.frame(); CHECK(!gGpuOff && gGpuLate == 1 && gGpuPictures > 150); }},
    {"GPU loses one", {{"baldur-gpu-turn", 2}}, Lost, [](World &w) { many(w); CHECK(gGpuOff && gGpuJobs == 9 && said("lost a picture")); }},
    {"GPU draws rubbish", {{"baldur-gpu-turn", 2}}, Wrong, [](World &w) { many(w); CHECK(gGpuOff && gGpuJobs == 6 && said("wrongly")); }},
    {"GPU turns the other way", {{"baldur-gpu-turn", 2}}, Reversed, [](World &w) { many(w); CHECK(!gGpuOff && gGpuOther && gGpuPictures > 300); }},
    {"GPU refuses", {{"baldur-gpu-turn", 1}}, Refuses, [](World &w) { many(w); CHECK(gGpuOff && !gGpuJobs); }},
    {"unknown value", {{"baldur-gpu-turn", 3}, {"baldur-turn-diff", 7}}, Good, [](World &w) { many(w); CHECK(!gGpuJobs && !gCount.compared); }},
};

int main(int count, char **names)
{
    int failed = 0;
    for (const Scenario &s : kScenarios) {
        if (count > 1 && !strstr(s.name, names[1])) continue;
        fflush(stdout);
        const pid_t child = fork();
        if (!child) {
            alarm(120);
            gArguments = s.arguments, gKind = s.kind;
            World *w = new World;
            s.run(*w);
            printf("ok      %-36s %3u by the processors, %3u by the GPU\n", s.name, gCount.cpu.count, gGpuPictures);
            if (getenv("SHOW")) fputs(gLog.c_str(), stdout);
            fflush(stdout);
            _exit(0);
        }
        int status = 1;
        waitpid(child, &status, 0);
        if (status) ++failed, printf("FAILED  %s (%#x)\n", s.name, status);
    }
    puts(failed ? "FAILED" : "ok");
    return failed != 0;
}

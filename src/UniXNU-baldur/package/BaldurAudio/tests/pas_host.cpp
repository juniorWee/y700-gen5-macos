// SPDX-License-Identifier: BSD-2-Clause-Patent
// Runs BaldurAudioPas.cpp (votes, load state, secure world, placing the firmware) against models of what it talks to, with the tablet's
// own firmware: pas_host GPT MODEM_A MODEM_B DIR (as firmware_host). The models check the order and every number; then each step is made
// to fail, and what was done before must be taken back. pas_host rails: only the votes for the microphones' supplies; needs no firmware.
#include "mock_kernel.h"
#include "../BaldurAudioPas.cpp"
#include "partitions.h"
#include <stdarg.h>
#include <string>
#include <vector>

volatile int32_t native_adsp_stats[16];
SimTask *const kernel_task = nullptr;
long sim_objects, sim_maps;

static uint64_t gTicks = 24000000;
static long gBroken, gBytes;
static bool gVerbose;
static std::string gStory;                      // what happened, one word each
static void wrong(const char *what, uint64_t v = 0) {++gBroken; printf("    RULE BROKEN: %s (%#llx) after \"%s\"\n", what, v, gStory.c_str());}
static void tell(const char *format, ...)
{
    char b[96]; va_list v; va_start(v, format); vsnprintf(b, sizeof b, format, v); va_end(v);
    if (!gStory.empty()) gStory += ' ';
    gStory += b;
}

// ---- memory -------------------------------------------------------------------------------------------------------------------------
static uint32_t gDb[BA_CMDDB_BYTES / 4], gRsc[0x4000], gMailbox[0x100], gIpcc[0x400];
static uint8_t *gRegion[2];                     // the DSP's memory: main, device tree
void *sim_physical(uint64_t pa, uint64_t n)
{
    if (pa == BA_CMDDB_PA && n == BA_CMDDB_BYTES) return gDb;
    if (pa == BA_RSC_PA && n == 0x10000) return gRsc;
    if (pa == BA_ADSP_PA && n == BA_ADSP_BYTES) return gRegion[0];
    if (pa == BA_ADSP_DTB_PA && n == BA_ADSP_DTB_BYTES) return gRegion[1];
    wrong("unknown memory mapped", pa);
    return nullptr;
}
extern "C" volatile uint32_t *baldur_audio_map(uint64_t pa, uint64_t n)
{
    if (pa == BA_QMP_PA && n == BA_QMP_BYTES) return gMailbox;
    wrong("unknown registers mapped", pa);
    return nullptr;
}

// ---- the vote controller ------------------------------------------------------------------------------------------------------------
static const QcomRscLayout kLayout = qcom_rsc_layout(0x00040000);
static struct {bool triggered, stuck, foreign; uint64_t doneAt; int fail, count;} rsc;
static bool gVoted, gLoaded;                    // the bus, the always-on processor
static uint32_t &tcs(uint32_t offset) {return gRsc[(BA_RSC_TCS + offset) / 4];}
static uint32_t &slot(uint32_t offset) {return tcs(kLayout.tcs_stride * BA_RSC_SLOT + offset);}
static void vote()
{
    if (tcs(kLayout.irq_clear)) {tcs(kLayout.irq_status) &= ~tcs(kLayout.irq_clear); tcs(kLayout.irq_clear) = 0;}
    const uint32_t control = slot(kLayout.control);
    if (!rsc.triggered && (control & 1u << 24)) {
        rsc.triggered = true;
        ++rsc.count;
        rsc.doneAt = gTicks + 24 * 40;
        slot(kLayout.status) = 0;
        slot(kLayout.cmd_data + 4) = 0;
        if (slot(kLayout.cmd_msgid) != 0x10108 || slot(kLayout.cmd_enable) != 1 || slot(kLayout.wait_for_cmpl) != 1 || control != (1u << 24 | 1u << 16))
            wrong("vote not set up as a waited-for write", slot(kLayout.cmd_msgid));
        const uint32_t address = slot(kLayout.cmd_addr), value = slot(kLayout.cmd_data);
        const char *name = address == 0x30010 ? "lcx" : address == 0x30020 ? "lmx" : address == 0x30030 ? "xo" : address == 0x50004 ? "LP0" :
                           address == 0x40100 ? "L15B" : address == 0x40104 ? "L15B.on" : address == 0x40200 ? "B1B" : address == 0x40204 ? "B1B.on" : "?";
        tell("%s=%#x", name, value);
        if (rsc.count == rsc.fail) rsc.stuck = true;
        else if (address == 0x50004) gVoted = value == 0x60003fffu;
    }
    if (!(control & 1u << 24)) rsc.triggered = false;
    if (rsc.triggered && !rsc.stuck && gTicks >= rsc.doneAt && !(slot(kLayout.status) & 1)) {
        slot(kLayout.cmd_data + 4) = 0x10100;
        slot(kLayout.status) = 1;
        tcs(kLayout.irq_status) |= 1u << BA_RSC_SLOT;
    }
}
static void makeDatabase()
{
    uint8_t *db = reinterpret_cast<uint8_t *>(gDb);
    memset(gDb, 0, sizeof gDb);
    gDb[1] = QCOM_CMD_DB_MAGIC;
    const struct {const char *name; uint32_t address; std::vector<uint16_t> aux;} entries[] = {
        {"lcx.lvl", 0x30010, {0, 16, 48, 56, 64, 80, 128, 192, 224, 256, 320, 384, 416, 432}}, {"lmx.lvl", 0x30020, {0, 16, 64, 128, 192, 256, 384, 416}},
        {"xo.lvl", 0x30030, {0, 1, 2, 3}}, {"LP0", 0x50004, {4, 0, 0, 0}},
        {"L15B_E0", 0x40100, {}}, {"B1B_E0", 0x40200, {}}};
    uint16_t slave[4] = {1, 0, 0x400, sizeof entries / sizeof *entries};       // id, headers, data, count
    memcpy(db + 8, slave, 8);
    unsigned at = 0, e = 0;
    for (const auto &x : entries) {
        uint8_t *h = db + 144 + 24 * e++;
        const uint16_t length = static_cast<uint16_t>(x.aux.size() * 2), offset = static_cast<uint16_t>(at);
        memcpy(h, x.name, strlen(x.name)); memcpy(h + 16, &x.address, 4); memcpy(h + 20, &length, 2); memcpy(h + 22, &offset, 2);
        memcpy(db + 144 + 0x400 + at, x.aux.data(), length);
        at += length;
    }
}

namespace {void barrier() {vote();}}

// ---- the always-on processor --------------------------------------------------------------------------------------------------------
static struct {bool deaf, ignores; uint64_t at; bool rung;} aop;
static void mailbox()
{
    if (gIpcc[3]) {
        if (gIpcc[3] != 0) wrong("another doorbell", gIpcc[3]);
        gIpcc[3] = 0;
    }
    if (aop.deaf) return;
    uint32_t *r = gMailbox;
    // Two milliseconds behind, one step at a time.
    if (gTicks < aop.at) return;
    aop.at = gTicks + 48000;
    if (r[9] == 0xffff && r[10] != 0xffff) {r[10] = 0xffff; return;}
    if (r[11] == 0xffff && r[5] != 0xffff) {r[5] = 0xffff; return;}
    if (r[6] == 0xffff && r[12] != 0xffff) {r[12] = 0xffff; return;}
    const uint32_t box = r[14] / 4;
    if (r[box] && !aop.ignores) {
        char text[0x68] = {};
        memcpy(text, &r[box + 1], 0x64);
        if (r[box] != 0x64) wrong("message length", r[box]);
        if (!strcmp(text, "{class: image, res: load_state, name: adsp, val: on}")) {gLoaded = true; tell("on");}
        else if (!strcmp(text, "{class: image, res: load_state, name: adsp, val: off}")) {gLoaded = false; tell("off");}
        else wrong("unknown message");
        r[box] = 0;
    }
}
static void makeMailbox()
{
    memset(gMailbox, 0, sizeof gMailbox);
    gMailbox[0] = 0x4d41494c; gMailbox[1] = 1; gMailbox[3] = 0xffff; gMailbox[13] = 0x100; gMailbox[14] = 0x100;
}

// ---- the secure world ---------------------------------------------------------------------------------------------------------------
static struct {int calls, fail, busy, sleeps; uint64_t result[2]; bool asleep; uint64_t wakeAt; bool known[2], ready[2], runs[2];} tz;
static const char *gDirectory;
static std::vector<uint8_t> whole(const char *name, unsigned piece)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s.b%02u", gDirectory, name, piece);
    std::vector<uint8_t> v;
    if (FILE *f = fopen(path, "rb")) {
        fseek(f, 0, SEEK_END); v.resize(static_cast<size_t>(ftell(f))); fseek(f, 0, SEEK_SET);
        if (fread(v.data(), 1, v.size(), f) != v.size()) v.clear();
        fclose(f);
    }
    return v;
}
struct Header {uint32_t type, offset, va, pa, file, memory, flags, align;};
static std::vector<Header> headersOf(const char *name)
{
    const std::vector<uint8_t> head = whole(name, 0);
    uint16_t count = 0; uint32_t table = 0;
    memcpy(&count, &head[44], 2); memcpy(&table, &head[28], 4);
    std::vector<Header> v(count);
    memcpy(v.data(), &head[table], 32u * count);
    return v;
}
// What the secure world gets: the first segment (the ELF headers), then the one that holds the hashes.
static std::vector<uint8_t> signedHeaders(const char *name)
{
    std::vector<uint8_t> m = whole(name, 0);
    const std::vector<Header> h = headersOf(name);
    for (unsigned i = 1; i < h.size(); ++i)
        if (((h[i].flags >> 24) & 7) == 2) {const std::vector<uint8_t> hash = whole(name, i); m.insert(m.end(), hash.begin(), hash.end()); break;}
    return m;
}
// The region must hold exactly what Android's files say, at the places their headers say, with zeros after each segment.
static void checkRegion(int which)
{
    const char *name = which ? "adsp_dtb" : "adsp";
    const std::vector<Header> all = headersOf(name);
    uint64_t lowest = ~0ull;
    for (int pass = 0; pass < 2; ++pass)
        for (unsigned i = 0; i < all.size(); ++i) {
            const Header &h = all[i];
            if (h.type != 1 || !h.memory || ((h.flags >> 24) & 7) == 2) continue;
            if (!pass) {if (h.pa < lowest) lowest = h.pa; continue;}
            const uint8_t *at = gRegion[which] + (h.pa - lowest);
            const std::vector<uint8_t> data = whole(name, i);
            if (h.file && (data.size() < h.file || memcmp(at, data.data(), h.file))) wrong("firmware not in its place", i);
            for (uint32_t k = h.file; k < h.memory; ++k) if (at[k]) {wrong("rest of a segment not cleared", i); break;}
        }
}
namespace {
Scm smcOnce(uint64_t call, uint64_t info, uint64_t a, uint64_t b, uint64_t c)
{
    const uint32_t service = call >> 8 & 0xff, command = call & 0xff;
    if ((call & ~0xffffull) != 0x42000000) wrong("not a silicon vendor's call", call);
    if (service == 0x24 && command == 3) {
        if (info || a) wrong("arguments of get-context", info);
        return {0, 0, tz.asleep && gTicks >= tz.wakeAt ? 1u : 0u};
    }
    if (service == 0x24 && command == 2) {
        if (info != 1 || a != 0x77 || !tz.asleep || gTicks < tz.wakeAt) wrong("resumed the wrong call or too early", a);
        tz.asleep = false;
        return {tz.result[0], tz.result[1], 0};
    }
    if (service != 2) {wrong("unknown service", service); return {static_cast<uint64_t>(-1), 0, 0};}
    if (tz.asleep) wrong("a second call while one sleeps", command);
    if (tz.busy) {--tz.busy; return {static_cast<uint64_t>(-12), 0, 0};}
    const int which = a == BA_PAS_ADSP ? 0 : a == BA_PAS_ADSP_DTB ? 1 : -1;
    if (which < 0) wrong("unknown image", a);
    Scm r = {0, 0, 0};
    static const char *const kNames[8] = {"?", "headers", "memory", "?", "?", "START", "stop", "known"};
    tell("%s%s", kNames[command & 7], which ? "(tree)" : "(dsp)");
    ++tz.calls;
    if (tz.calls == tz.fail) return {static_cast<uint64_t>(-3), 0, 0};
    switch (command) {
    case 7: if (info != 1) wrong("descriptor", info); r.x1 = 1; break;
    case 1: {
        if (info != 0x82) wrong("descriptor", info);
        const std::vector<uint8_t> m = signedHeaders(which ? "adsp_dtb" : "adsp");
        if (m.size() != (which ? 4044 : 8204) || memcmp(reinterpret_cast<const void *>(b), m.data(), m.size())) wrong("not the signed headers", m.size());
        tz.known[which] = true;
        break;
    }
    case 2:
        if (info != 3 || !tz.known[which] || b != (which ? BA_ADSP_DTB_PA : BA_ADSP_PA) || c != (which ? 0x2c000 : 0x4600000)) wrong("memory", b);
        tz.ready[which] = true;
        break;
    case 5:
        if (info != 1 || !tz.known[which] || !tz.ready[which]) wrong("start before headers and memory", a);
        if (!gVoted || !gLoaded) wrong("start without votes");
        if (sim_maps > 1) wrong("the region is still mapped", static_cast<uint64_t>(sim_maps));     // 1: the vote controller
        if (!which && !tz.runs[1]) wrong("DSP before its device tree");
        checkRegion(which);
        tz.runs[which] = true;
        break;
    case 6:
        if (info != 1 || !tz.runs[which]) wrong("stop of something that does not run", a);
        if (!which) wrong("the DSP was stopped");
        tz.runs[which] = false;
        break;
    default: wrong("unknown command", command);
    }
    if (tz.sleeps) {
        --tz.sleeps;
        tz.asleep = true;
        tz.wakeAt = gTicks + 24000 * 30;
        tz.result[0] = r.x0; tz.result[1] = r.x1;
        return {2, 0, 0x77};
    }
    return r;
}
}

// ---- time, heap, log ----------------------------------------------------------------------------------------------------------------
static void pass(uint64_t ticks)
{
    for (const uint64_t end = gTicks + ticks; gTicks < end;) {
        gTicks += end - gTicks < 480 ? end - gTicks : 480;
        vote();
        mailbox();
    }
}
uint64_t mach_absolute_time(void) {return ++gTicks;}
void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) {*ns = t * 125 / 3;}
struct IOLock {int held;};
IOLock *IOLockAlloc(void) {return new IOLock{0};}
void IOLockLock(IOLock *l) {if (l->held++) wrong("lock taken twice");}
void IOLockUnlock(IOLock *l) {if (--l->held) wrong("lock not held");}
void *IOMallocZero(size_t n) {gBytes += static_cast<long>(n); return calloc(1, n);}
void *IOMallocData(size_t n) {gBytes += static_cast<long>(n); return malloc(n);}
void IOFree(void *p, size_t n) {gBytes -= static_cast<long>(n); free(p);}
void IOFreeData(void *p, size_t n) {IOFree(p, n);}
extern "C" void IOSleep(unsigned ms) {pass(ms * 24000ull);}
extern "C" void IODelay(unsigned us) {pass(us * 24ull);}
extern "C" void IOLog(const char *format, ...)
{
    if (!gVerbose) return;
    printf("    [%8.1f] ", static_cast<double>(gTicks) / 24000);
    va_list v; va_start(v, format); vprintf(format, v); va_end(v);
}

// ---- the runs -----------------------------------------------------------------------------------------------------------------------
static void fresh()
{
    gStory.clear();
    rsc = {}; aop = {}; tz = {};
    gVoted = gLoaded = false;
    memset(gRsc, 0, sizeof gRsc); memset(gIpcc, 0, sizeof gIpcc);
    gRsc[0] = 0x00040000;                       // version 4: the later register layout
    slot(kLayout.status) = 1;
    makeDatabase();
    makeMailbox();
    memset(gRegion[0], 0xa5, BA_ADSP_BYTES);    // what a boot stage may have left there
    memset(gRegion[1], 0xa5, BA_ADSP_DTB_BYTES);
}
// What must be true after a start that did not come to its end.
static void takenBack(const char *when)
{
    if (tz.runs[0] || tz.runs[1]) wrong(when, 1);
    if (gVoted || (gLoaded && !aop.ignores)) wrong(when, 2);
}
static int start(unsigned stop) {
    const long objects = sim_objects, bytes = gBytes, maps = sim_maps;
    const int rc = baldur_audio_dsp_start(stop, 0, gIpcc);
    if (sim_objects != objects || gBytes != bytes || sim_maps != maps) wrong("memory or mappings left behind", static_cast<uint64_t>(gBytes - bytes));
    return rc;
}

// A supply: its voltage, then on; nothing at all when only asked, when it is unknown, or when the slot is somebody else's.
static int rails()
{
    gRegion[0] = static_cast<uint8_t *>(malloc(BA_ADSP_BYTES));
    gRegion[1] = static_cast<uint8_t *>(malloc(BA_ADSP_DTB_BYTES));
    fresh();
    const long objects = sim_objects, bytes = gBytes, maps = sim_maps;
    if (baldur_audio_rail("L15B_E0", 0, true) || rsc.count) wrong("only asking votes");
    if (baldur_audio_rail("L99Z_E0", 1800, true) != -2 || baldur_audio_rail("L99Z_E0", 1800, false) != -2 || rsc.count) wrong("an unknown supply is voted for");
    if (baldur_audio_rail("L15B_E0", 1800, false) || gStory != "L15B=0x708 L15B.on=0x1") wrong("not the expected votes");
    gStory.clear();
    if (baldur_audio_rail("B1B_E0", 0, false) || gStory != "B1B.on=0x1") wrong("the voltage of the shared supply is touched");
    for (int n = 1; n <= 2; ++n) {
        fresh();
        rsc.fail = n;
        if (baldur_audio_rail("L15B_E0", 1800, false) != -5 || rsc.count != n) wrong("a missing answer is not reported", static_cast<uint64_t>(n));
    }
    fresh(); slot(kLayout.status) = 0;
    if (baldur_audio_rail("L15B_E0", 1800, false) != -5 || rsc.count) wrong("a busy slot was used");
    fresh(); gDb[1] = 0;
    if (baldur_audio_rail("L15B_E0", 1800, false) != -12 || rsc.count) wrong("no command database");
    if (sim_objects != objects || gBytes != bytes || sim_maps != maps) wrong("memory or mappings left behind");
    printf("supplies of the microphones: %s\n", gBroken ? "FAILED" : "ok");
    return gBroken != 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "rails")) return rails();
    if (argc < 5 || !partitions(argv[1], argv[2], argv[3])) return 2;
    gDirectory = argv[4];
    gVerbose = argc > 5;
    gRegion[0] = static_cast<uint8_t *>(malloc(BA_ADSP_BYTES));
    gRegion[1] = static_cast<uint8_t *>(malloc(BA_ADSP_DTB_BYTES));
    static const char kGood[] = "known(dsp) known(tree) LP0=0x60003fff on lcx=0xb lmx=0x6 xo=0x3 headers(tree) memory(tree) START(tree) headers(dsp) memory(dsp) START(dsp)";

    fresh();
    const uint64_t began = gTicks;
    int rc = start(0);
    printf("start: rc=%d, %.0f ms of waiting\n       %s\n", rc, static_cast<double>(gTicks - began) / 24000, gStory.c_str());
    if (rc || gStory != kGood || !tz.runs[0] || !tz.runs[1] || !gVoted || !gLoaded) wrong("not the expected start");

    for (unsigned stop = 1; stop <= 2; ++stop) {
        fresh();
        rc = start(stop);
        printf("stop %u: rc=%d\n       %s\n", stop, rc, gStory.c_str());
        if (rc != 1) wrong("stop not reported");
        takenBack("not taken back after a stop");
    }
    fresh();
    tz.busy = 15; tz.sleeps = 3;
    if (start(0) || gStory != kGood) wrong("busy or sleeping secure world");

    int failures = 0;
    for (int n = 1; n <= 8; ++n) {              // calls 1 and 2 only ask
        fresh();
        tz.fail = n;
        rc = start(0);
        if (n <= 2 ? rc != 0 : rc >= 0) wrong("secure world's refusal not reported", static_cast<uint64_t>(n));
        if (n > 2) {takenBack("not taken back after a refusal"); ++failures;}
    }
    for (int n = 1; n <= 4; ++n) {              // LP0, lcx, lmx, xo: no answer. The slot stays with that request, so nothing can be voted after it
        fresh();
        rsc.fail = n;
        rc = start(0);
        if (n == 4 ? rc != 0 : rc >= 0) wrong("missing vote not reported", static_cast<uint64_t>(n));
        if (n < 4 && (tz.runs[0] || tz.runs[1] || gLoaded)) wrong("not taken back after a missing vote");
        failures += n < 4;
    }
    fresh(); slot(kLayout.status) = 0;          // somebody else works on the slot
    if (start(0) >= 0 || rsc.count) wrong("a busy slot was used");
    fresh(); gDb[1] = 0;
    if (start(0) >= 0 || rsc.count) wrong("no command database");
    fresh(); gRsc[0] = 0xffffffff;
    if (start(0) >= 0 || rsc.count) wrong("no vote controller");
    fresh(); aop.deaf = true;
    if (start(0) >= 0 || rsc.count || tz.calls) wrong("deaf always-on processor");
    fresh(); aop.ignores = true;
    if (start(0) >= 0 || tz.known[0] || tz.known[1]) wrong("load state not taken");
    takenBack("not taken back after an ignored message");
    fresh(); gMailbox[0] = 0;
    if (start(0) >= 0 || rsc.count) wrong("no mailbox");
    fresh(); unready = 1;
    if (start(0) >= 0 || rsc.count || tz.calls) wrong("no storage");
    unready = 0;
    int read = 0;
    for (int n = 1; n < 1200; n = n * 5 / 4 + 1) {
        fresh();
        failEvery = n; reads = 0;
        rc = start(0);
        failEvery = 0;
        if (rc < 0) {takenBack("not taken back after a read failure"); ++read;}
        else if (gStory != kGood) wrong("started although a read failed");
    }
    fresh();
    if (baldur_audio_dsp_look(0) || !gStory.empty() || rsc.count) wrong("the look touches something");
    printf("%d refusals and missing answers and %d read failures: %s\n", failures + 7, read, gBroken ? "FAILED" : "everything taken back each time");
    printf(gBroken ? "FAILED\n" : "ok\n");
    return gBroken != 0;
}

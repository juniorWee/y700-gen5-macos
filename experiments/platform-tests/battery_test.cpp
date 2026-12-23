// The real BaldurBattery.cpp, GLINK, SMEM and SMP2P code against a made-up SOCCP. Scenarios: see main().
#include "hostkit.h"
#include "BaldurPlatform.h"
extern "C" {
#include "QcomGlink.h"
#include "QcomSmem.h"
#include "QcomSmp2p.h"
}
#include <string>
alignas(4096) static uint8_t gSmem[0x200000];
static uint8_t gMutex[0x1000], gIpcc[0x1000];
static unsigned gBells, gStateBells, gMutexWrites;
uint8_t *host_map(uint64_t base, uint64_t size)
{
    if (base == 0x81d00000 && size == 0x200000) return gSmem;
    if (base == 0x1f43000) return gMutex;
    if (base == 0x1106000) return gIpcc;
    printf("mapping of %#llx?\n", base); exit(1);
}
uint32_t host_rd(volatile uint8_t *at) { return *(volatile uint32_t *)at; }
void host_wr(volatile uint8_t *at, uint32_t value)
{
    if (at == gIpcc + 0x0c) { CHECK(value == (13u << 16) || value == (13u << 16 | 2)); ++(value & 2 ? gStateBells : gBells); return; }
    CHECK(at == gMutex); ++gMutexWrites;
    *(volatile uint32_t *)at = value;
}

static QcomSmem gS; static QcomSmemPartition gP; static uint32_t gFifo = 0x4000, gIndices = 32;   // what the boot loader made
static void w32(uint32_t at, uint32_t v) { *(uint32_t *)(gSmem + at) = v; }
static volatile uint32_t *theItem(uint16_t id, uint32_t *size = nullptr)
{
    uint32_t at, n; if (qcom_smem_find(&gS, &gP, id, &at, &n)) return nullptr; if (size) *size = n; return (volatile uint32_t *)(gSmem + at);
}
static void makeSmem()
{
    const uint32_t toc = 0x1ff000, part[2] = {0x10000, 0x20000}, bytes[2] = {0x10000, 0x20000}, hosts[2] = {QCOM_SMEM_HOST_GLOBAL * 0x10001u, 19u << 16};
    w32(toc, 0x434f5424); w32(toc + 4, 1); w32(toc + 8, 2);
    for (int i = 0; i < 2; ++i) {
        const uint32_t e = toc + 32 + 48 * i;
        w32(e, part[i]); w32(e + 4, bytes[i]); w32(e + 12, hosts[i]); w32(e + 16, 64);
        w32(part[i], 0x54525024); w32(part[i] + 4, hosts[i]); w32(part[i] + 8, bytes[i]); w32(part[i] + 12, 32); w32(part[i] + 16, bytes[i]);
    }
    gS = {gSmem, sizeof gSmem};
    CHECK(!qcom_smem_partition(&gS, 0, 19, &gP));
}

// ---- the made-up SOCCP ----
struct Fake {
    QcomGlink g; QcomSmp2p p; QcomGlinkChannel *ch; uint8_t storage[4096];
    bool reopens, lateEntry, entered, dead, mute, noPong; int refused, silent;
    int32_t battery[32], usb[16]; unsigned gets, subs, answers; uint32_t queue[64][6]; unsigned n; uint32_t ping;
} F;
static void soccpState(void *, QcomGlinkChannel *, int up) { printf("%30s SOCCP: channel %s\n", "", up ? "up" : "down"); }
static void push(uint32_t type, uint32_t opcode, uint32_t property, uint32_t value, uint32_t result)
{
    CHECK(F.n < 64); const uint32_t m[6] = {32778, type, opcode, property, value, result}; memcpy(F.queue[F.n++], m, sizeof m);
}
static bool gLeaving; static unsigned gEnding;
static void soccpReceive(void *, QcomGlinkChannel *, const uint8_t *d, uint32_t length)
{
    uint32_t w[7] = {}; memcpy(w, d, length < 28 ? length : 28);
    CHECK(w[0] == 32778);                                                         // the battery manager only
    if (w[1] == 2 && w[2] == 4) { CHECK(length == 28 && !(w[3] | w[4] | w[5] | w[6])); ++F.subs; if (!F.mute) push(2, 4, 0, 0, 0); return; }
    if (w[1] == 2 && w[2] == 0x47) { CHECK(length == 16 && !w[3]); ++gEnding; if (!F.mute) push(2, 0x47, 0, 0, 0); return; }   // "the system goes"
    CHECK(w[1] == 1 && (w[2] == 0x30 || w[2] == 0x32) && length == 24);           // anything that sets something fails the test here
    CHECK(w[3] == 0 && w[5] == 0 && w[4] < (w[2] == 0x30 ? 32u : 16u));
    ++F.gets;
    if (F.mute || (w[2] == 0x30 && int(w[4]) == F.silent)) return;
    push(1, w[2], w[4], uint32_t(w[2] == 0x30 ? F.battery[w[4]] : F.usb[w[4]]), w[2] == 0x30 && int(w[4]) == F.refused ? 1 : 0);
}
static void bell(void *) {}
static void soccpThread(void *, wait_result_t)
{
    for (;;) {
        IOSleep(1);
        if (F.dead) continue;
        volatile uint32_t *ours = theItem(616);
        if (ours && ours[0] == QCOM_SMP2P_MAGIC && ours[1]) {
            if (!F.entered) { CHECK(!qcom_smp2p_add_entry(&F.p, "slave-kernel")); qcom_smp2p_update(&F.p, 0, ~0u, 6); F.entered = true; }
            F.p.in = ours; const int at = qcom_smp2p_find_in(&F.p, "master-kernel");
            const uint32_t v = at < 0 ? 0 : qcom_smp2p_in_value(&F.p, at);
            if ((v & 0x100) && !(F.ping & 0x100) && !F.noPong) qcom_smp2p_update(&F.p, 0, 0x200, ~qcom_smp2p_out_value(&F.p, 0) & 0x200);
            F.ping = v;
        }
        volatile uint32_t *d = theItem(478); if (!d) continue;
        if (F.reopens && F.ch->up && d[0] != d[1] && *(volatile uint16_t *)(F.g.rx.data + d[0]) == QCOM_GLINK_VERSION) {
            F.ch->open_sent = F.ch->open_acked = F.ch->remote_open = F.ch->up = F.ch->intent_asked = 0;
            for (auto &l : F.ch->local) l.advertised = l.busy = 0; for (auto &r : F.ch->remote) r.valid = 0;
        }
        const int rc = qcom_glink_poll(&F.g); CHECK(rc >= 0);
        if (F.ch->up && F.n && !qcom_glink_send(&F.g, F.ch, F.queue[0], 24)) { ++F.answers; memmove(F.queue, F.queue + 1, sizeof F.queue[0] * --F.n); }
    }
}
static void startSoccp()
{
    CHECK(!qcom_smem_alloc(&gS, &gP, 617, QCOM_SMP2P_ITEM_BYTES)); qcom_smp2p_init_out(&F.p, theItem(617), 19, 0);
    if (!F.lateEntry) { qcom_smp2p_add_entry(&F.p, "slave-kernel"); qcom_smp2p_update(&F.p, 0, ~0u, 6); F.entered = true; }
    CHECK(!qcom_smem_alloc(&gS, &gP, 478, gIndices) && !qcom_smem_alloc(&gS, &gP, 479, gFifo) && !qcom_smem_alloc(&gS, &gP, 480, gFifo));
    volatile uint32_t *d = theItem(478);
    qcom_glink_init(&F.g, {&d[3], &d[2], (volatile uint8_t *)theItem(480), gFifo}, {&d[1], &d[0], (volatile uint8_t *)theItem(479), gFifo}, bell, nullptr);
    static const QcomGlinkClient c = {soccpState, soccpReceive};
    F.ch = qcom_glink_channel(&F.g, "PMIC_RTR_SOCCP_APPS", 1024, 4, F.storage, &c, nullptr, 1);
    thread_t t; kernel_thread_start(soccpThread, nullptr, &t); thread_set_thread_name(t, "SOCCP");
}
static void bootState(void *, QcomGlinkChannel *, int) {}
static void bootReceive(void *, QcomGlinkChannel *, const uint8_t *, uint32_t) {}
// The boot loader's session: it opens the link, asks a few things and vanishes without a word, with messages for it still unread.
static void bootLoader()
{
    static QcomGlink g; static uint8_t st[4096]; volatile uint32_t *d = theItem(478);
    qcom_glink_init(&g, {&d[1], &d[0], (volatile uint8_t *)theItem(479), gFifo}, {&d[3], &d[2], (volatile uint8_t *)theItem(480), gFifo}, bell, nullptr);
    static const QcomGlinkClient c = {bootState, bootReceive};
    QcomGlinkChannel *ch = qcom_glink_channel(&g, "PMIC_RTR_SOCCP_APPS", 1024, 4, st, &c, nullptr, 0);
    for (int i = 0; i < 100 && !ch->up; ++i) { CHECK(qcom_glink_poll(&g) >= 0); IOSleep(2); }
    CHECK(ch->up);
    for (int i = 0; i < 700; ++i) { const uint32_t m[6] = {32778, 1, 0x30, 0, 4, 0}; qcom_glink_send(&g, ch, m, 24); CHECK(qcom_glink_poll(&g) >= 0); IOSleep(3); }   // around the ring
    for (int i = 0; i < 3; ++i) push(2, 7, 0, 0, 0);
    IOSleep(50);
    printf("%30s boot loader gone, indices %#x %#x %#x %#x\n", "", d[0], d[1], d[2], d[3]);
    CHECK(d[3] != d[2]);
}

// ---- what the driver publishes ----
static BaldurBatterySnapshot gLast; static unsigned gPublished;
bool baldur_platform_smart_battery_publish(const BaldurBatterySnapshot &s) { gLast = s; ++gPublished; return true; }

int main(int argc, char **argv)
{
    const std::string what = argc > 1 ? argv[1] : "reopen";
    host_begin("main");
    makeSmem();
    F.refused = F.silent = -1; F.reopens = what != "stays"; F.lateEntry = what == "late" || what == "fresh"; F.noPong = what == "nopong";
    const int32_t full[21] = {1, 1, 1, 3, 8764, 99, 4290000, 4300000, 4550000, -9100000, 0, 0, 2630, 0, 7891000, 7, 9000000, 8958000, 0, 1500, 65535};
    memcpy(F.battery, full, sizeof full);
    const int32_t usb[8] = {1, 9000000, 0, 2900000, 3000000, 3000000, 6, 6}; memcpy(F.usb, usb, sizeof usb);
    if (what == "refused") F.refused = 5;
    if (what == "small") { gFifo = 0x400; gIndices = 16; }
    if (what == "tiny") gFifo = 128;
    if (what == "silent") F.silent = 20;
    if (what != "nothing") { startSoccp(); if (what != "fresh" && what != "tiny") bootLoader(); }
    F.gets = F.subs = 0; const unsigned before = gPublished;
    if (what == "level1") {
        F.dead = true; IOSleep(5);
        static uint8_t copy[sizeof gSmem]; memcpy(copy, gSmem, sizeof copy);
        baldur_platform_battery(1); IOSleep(60000);
        CHECK(!memcmp(copy, gSmem, sizeof copy) && !gBells && !gStateBells && !gMutexWrites && !F.gets);
        printf("OK level1: nothing written\n"); return 0;
    }
    if (what == "deaf") F.dead = true;
    if (what == "mute") F.mute = true;
    if (what == "crashed") qcom_smp2p_update(&F.p, 0, ~0u, 7);
    if (what == "reopen") host_boot_arg("baldur-battery-ending", 1);
    baldur_platform_battery(2);
    if (what == "nothing") { IOSleep(1000); CHECK(host_count("no shared memory partition") || host_count("battery:")); CHECK(!gBells && !gPublished); printf("OK nothing\n"); return 0; }
    if (what == "tiny") { IOSleep(5000); CHECK(host_count("item 479 has 128 bytes, 256 needed") == 1 && host_count("battery: off") == 1 && !gBells); printf("OK tiny\n"); return 0; }
    if (what == "crashed") { IOSleep(5000); CHECK(host_count("CRASHED") == 1 && !gBells && !F.gets); printf("OK crashed\n"); return 0; }
    if (what == "deaf") { IOSleep(120000); CHECK(host_count("no channel after 30 s") == 1 && !gPublished && baldur_platform_battery_temp_deci() == -1000 && baldur_platform_usb_online() == -1); printf("OK deaf, %u doorbells\n", gBells + gStateBells); return 0; }
    if (what == "mute") { IOSleep(120000); CHECK(!gPublished && F.gets > 3 && F.gets < 40 && baldur_platform_battery_temp_deci() == -1000); printf("OK mute, %u requests\n", F.gets); return 0; }
    IOSleep(8000);
    CHECK(gPublished > before);
    CHECK(gLast.present && gLast.external && gLast.externalKnown && gLast.charging && !gLast.full && !gLast.critical && gLast.percent == 88 && gLast.voltageMv == 4300 && gLast.currentMa == 9100);
    CHECK(gLast.temperatureKnown && gLast.temperatureCenti == 2630 && baldur_platform_battery_temp_deci() == 263 && baldur_platform_usb_online() == 1);
    CHECK(gLast.designMah == 9000 && gLast.fullMah == 8958 && gLast.remainingMah == 7891 && gLast.cycles == 7 && gLast.toFullMin == 25);
    CHECK(gLast.adapterFamily == 0xe000400au && gLast.adapterMv == 9000 && gLast.adapterMa == 3000 && gLast.adapterWatts == 27);
    CHECK(what == "refused" ? gLast.healthPercent == 100 && host_count("health not available") == 1 : gLast.healthPercent == 99);
    CHECK(F.subs == 1 && host_count(what == "nopong" ? "ping NOT answered" : "ping answered") == 1);
    if (what == "stays" || what == "late") CHECK(what != "stays" || host_count("opening it") == 1);
    const unsigned quiet = gPublished; const unsigned asked = F.gets;
    IOSleep(60000);
    CHECK(gPublished >= quiet + 2 && gPublished <= quiet + 4 && F.gets - asked < 80);
    // The charger is pulled: the SOCCP says "changed", macOS must know within two seconds.
    F.battery[0] = 2; F.battery[9] = 850000; F.battery[20] = 36000; F.usb[0] = 0; push(2, 7, 0, 0, 0);
    IOSleep(2000);
    CHECK(!gLast.external && gLast.externalKnown && !gLast.charging && gLast.currentMa == -850 && baldur_platform_usb_online() == 0);
    CHECK(what == "silent" ? gLast.toEmptyMin == 557 /* reckoned by the driver: 7891 mAh at 850 mA */ : gLast.toEmptyMin == 600);
    F.battery[4] = 149; IOSleep(21000);
    CHECK(gLast.percent == 1 && gLast.critical);
    if (what == "silent") CHECK(host_count("no answer to \"time to empty\"") >= 1);
    if (what == "dies") {
        F.mute = true; IOSleep(200000);
        CHECK(host_count("no complete readings") == 1 && baldur_platform_battery_temp_deci() == -1000 && baldur_platform_usb_online() == -1);
        F.mute = false; IOSleep(30000); CHECK(baldur_platform_battery_temp_deci() == 263);
        qcom_smp2p_update(&F.p, 0, 1, 1); IOSleep(1000);
        CHECK(host_count("reports a crash") == 1 && baldur_platform_battery_temp_deci() == -1000);
        const unsigned end = gBells; IOSleep(100000); CHECK(gBells == end);
    }
    if (what == "garbage") {   // the FIFO holds nonsense: stop, do not answer
        volatile uint32_t *d = theItem(478); F.dead = true; IOSleep(5);
        *(volatile uint32_t *)((volatile uint8_t *)theItem(480) + d[3]) = 0x7777; d[3] = (d[3] + 8) % gFifo; IOSleep(1000);
        CHECK(host_count("holds no valid message") == 1); const unsigned end = gBells; IOSleep(100000); CHECK(gBells == end);
    }
    if (what == "reopen" || what == "stays") {   // a restart: with baldur-battery-ending=1 told and answered; channel closed by both, silence
        gLeaving = true; IOSleep(3000);
        const unsigned told = what == "reopen";
        CHECK(gEnding == told && host_count("the system goes: answered") == told && host_count("the system goes") == told && host_count("closed by both") == 1);
        const unsigned end = gBells; IOSleep(10000); CHECK(gBells == end);
    }
    printf("OK %s: %u published, %u requests, %u answers, %u + %u doorbells, mutex %u\n", what.c_str(), gPublished, F.gets, F.answers, gBells, gStateBells, gMutexWrites);
    return 0;
}

// Other packages' halves: no monitor, no SMC to publish, no restart under way.
extern "C" void baldur_dp_pan_state(int) {}
extern "C" void baldur_dp_pan_receive(const uint8_t *, uint32_t) {}
extern "C" int baldur_dp_pan_next(uint32_t *) { return 0; }
extern "C" void baldur_dp_pan_sent(int) {}
extern "C" uint32_t baldur_dp_pan_pace(uint32_t ms) { return ms; }
bool baldur_platform_smc_publish(void) { return true; }
bool baldur_platform_leaving(void) { return gLeaving; }

// SPDX-License-Identifier: BSD-2-Clause-Patent
// A real system sleep in the manner of Linux's s2idle: every core but the boot core stands still in its own kernel thread, interrupts masked,
// in WFI or in the retention state that baldur-cpuidle already uses; the boot core looks for the power key twenty times a second and pings
// the hypervisor's watchdog (with baldur-sleep-line the key and a clock ring by themselves, and it hardly ever looks). No core is switched off,
// no cluster state is asked for (but see baldur-sleep-deep), no supply vote is touched:
// nothing has to be restored but the clock. Off by default. docs/baldur-idle.md has the tests.
//
//   baldur-sleep=0  nothing (macOS stays forbidden to sleep, the device tree's sleep-disabled)
//               =1  the board alone: macOS is not told, its drivers do not stop, all cores stand still. Only with -test or -dark below
//               =2  macOS may sleep; its cores wait in WFI
//               =3  the same, and they wait in retention
//                  A `sysctl debug.baldur_sleep_level` goes down from there and up again while macOS runs
//   baldur-sleep-max=<s>    wakes by itself after that time (0: only by the power key). Without it: 30 with -test, else 120. At most 45 s if the
//                           sensors of the audio DSP cannot be brought to rest before it (it crashes when nobody serves it for about a minute,
//                           docs/baldur-sensors.md) or a cover's magnet is watched. `sysctl debug.baldur_sleep_most` changes it
//   baldur-sleep-test=<s>   sleeps by itself so long after this driver's start (at level 1 first in WFI, from the second time in retention)
//   baldur-sleep-count=<n>  so many times (1), -gap=<s> apart (60)
//   baldur-sleep-weigh=1    at level 1 in a test and without a charger: the battery's charge is read before and after each sleep and around the same time awake
//                           with the screen dark; the log says what each kind takes. Use -max=40 with it
//   baldur-sleep-deep=1     the last core asks for the chip's own deepest state (IdlePolicy.h, Descent): at level 1 only in a test, with
//                           baldur-sleep-line and after two sleeps in which that line's alarm rang, so from the fifth on; daily use makes these four
//                           short ones first, at level 1; a sleep that macOS begins itself before that waits in retention. Needs baldur-cpuidle=1 or more. Shows only that the firmware takes it and comes back:
//                           the chip's supplies stay on as long as our drivers' votes stand
//   baldur-sleep-line=1     the power key and the alarm of the power chips' clock wake the boot core over the wake controller (WakeLine.h), which needs no
//                           supply that a deep sleep takes away: at level 1 from the third sleep of a test on, else always. The core's own timer stays as a
//                           reserve, every 10 s; the log says how often it was needed
//   baldur-sleep-lists=1    the power controller gets its own lists for the deepest state (SleepLists.h), with what stands anyway, the same in both: no supply
//                           changes, and the log says whether it sent them (the memory's clock is the witness). After a sleep in which that state was granted
//                     =2, 3 the same, and once it has sent them, the sleeping one takes away what kMayGo names, up to that stage.
//                           `sysctl debug.baldur_sleep_lists` changes it while macOS runs
//                     =4    and the last: no bus, no supply's level and not the crystal, so the chip's main supply goes off. Only with the storage at rest, the radio
//                           off (baldur-wifi-sleep=2), baldur-llcc-island=1, the display's settings saved (baldur-panelsleep=7) and baldur-sleep-line=1; else it
//                           is stage 3, and the log says why
//                     =5    and then the storage's clock and two of its supplies, if its chip sleeps (baldur-sleep-storage=4); else it is stage 4
//   baldur-sleep-storage=1  the last core puts the storage's link into Hibern8 and stops its clocks, and the same core brings them back and looks whether the
//                           controller and the SMMU still know what they knew (ShengUfs, RootRest.h). If not, the machine stops there: a controller without its
//                           list would write anywhere
//                       =2  and lets its two power domains go. `sysctl debug.baldur_sleep_storage` changes it while macOS runs
//                       =3  and switches off the crystal's clock for its PHY (TCSR), as Linux and Android do
//                       =4  and tells the storage's chip itself to sleep, before all that, and to wake up after it (START STOP UNIT), as Linux and Android do
//   baldur-sleep-votes=15   in the last stage of the lists the last core takes back clock votes of whoever rests, and gives them again before anybody runs: 1 the
//                           serial blocks', 2 the radio's link's, 4 the graphics block's, 8 the boot program's (SleepKept.h; live: debug.baldur_sleep_votes; default 0)
//   baldur-sleep-watchdog=1 the hypervisor's watchdog is off while the chip is in its deepest state, as Linux has it. Otherwise it stays armed and every look serves it.
//                           Live: debug.baldur_sleep_watchdog; default 0
//   baldur-sleep-lab=1      for tests: `sysctl debug.baldur_sleep_try="SN0:0 xo.lvl:0:3"` puts these requests into the lists as well, once they are proven, to
//                           find out what holds the memory and the main supply. A supply that a driver needs while all cores rest is lost to it: with
//                           somebody beside the tablet, or with that driver left out. `sysctl debug.baldur_sleep_radio=1` lets the radio rest as in a sleep
//                           (debug.baldur_wifi_sleep says how), 0 brings it back, while macOS runs. And after each deepest sleep the log says which chips
//                           have forgotten their settings (SleepKept.h)
//   baldur-sleep-dark=<s>   daily use, at any level: a tablet closed by its key or a cover sleeps after so long (SleepDaily.h), if no sound plays, no monitor is
//                           on and nothing uses the USB port; 0: never. At level 1 each sleep is as deep as the ones before it have proven safe, as in a test.
//                           `sysctl debug.baldur_sleep_after` changes it while macOS runs, debug.baldur_sleeps says how it went
//
// The kernel's half is patches/xnu-12377/0130-baldur-s2idle.patch. A core that does not follow within a second ends the sleep before it
// begins. If the waiting itself hangs, nobody pings the watchdog: the tablet restarts into Android after 30 s.
#include <IOKit/IOLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/IOService.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <kern/thread.h>
#include <pexpert/pexpert.h>

#include "BaldurIdle.h"
#include "BaldurPlatform.h"
#include "BaldurSwitch.h"
#include "IdlePolicy.h"
#include "Away.h"
#include "LastClocks.h"
#include "WakeProbe.h"
#include "LastWords.h"
#include "SleepKept.h"
#include "PmicBus.h"
#include "BaldurWakeLine.h"
#include "../BaldurPower/MemoryPolicy.h"
#include "RpmhTurn.h"
#include "SleepDaily.h"
#include "WakeDate.h"
#include "SleepLists.h"
#include "BaldurDepth.h"
#include "SleepRequests.h"
#include "SleepWeight.h"
#include "Sm8750MmVotes.h"

// osfmk/arm64/cpu.c's, from the patch.
struct baldur_sleep_board {
    uint32_t size, version;
    void (*before)(void);
    void (*lines)(bool off);
    void (*wait)(int cpu);
    int (*look)(bool first, uint32_t *wait_ms);
    void (*awake)(int why);
    uint32_t line;
};
struct baldur_sleep_told {
    uint32_t size;
    int32_t why;
    uint32_t missing, looks, early, taken, line, stray, woken, park_us, stop_us, back_us, runs;
    uint64_t slept;
};
constexpr uint32_t kBoardVersion = 3;                                                       // BALDUR_BOARD
static_assert(sizeof(baldur_sleep_board) == 56 && sizeof(baldur_sleep_told) == 64, "differs from osfmk/arm64/cpu.c");

extern "C" {
int baldur_sleep_arm(const struct baldur_sleep_board *board, uint32_t may);                 // 0130-baldur-s2idle.patch; else -99
int baldur_sleep_run(void (*quiesce)(void), void (*active)(void));
void baldur_sleep_last(struct baldur_sleep_told *out, uint32_t size);
void baldur_sleep_force(bool on);
extern volatile uint32_t sm8750_mm_votes[SM8750_MM_WORDS];                                  // package/BaldurQcom/RpmhTurn.c
void clock_wakeup_calendar(void);
void boot_reset_watchdog_ping(void);                                                        // package/BootReset.c
int boot_reset_watchdog_sleep_suspend(void);                                                // 0: off, or nobody serves it
void boot_reset_watchdog_sleep_resume(void);
void iceland_gpu_sleep(bool entering);                                                      // package/adreno840
void boot_log_flush_now(void) __attribute__((weak_import));                                 // package/BootLog.c: the log so far, to flash
void baldur_battery_slept(void) __attribute__((weak_import));                               // package/BaldurPlatform: its readings are old
const char *baldur_platform_stays(void) __attribute__((weak_import));                       // why no sleep may begin: an empty battery, the system goes
void baldur_screen_idle(bool dark) __attribute__((weak_import));                            // package/BaldurPlatform
extern volatile int32_t native_audio_stats[16] __attribute__((weak_import));                // package/BaldurAudio: [4] periods sent
_Bool baldur_sensors_rest(_Bool rest, uint32_t ms) __attribute__((weak_import));            // package/BaldurSensors
_Bool baldur_sensors_dead(void) __attribute__((weak_import));
_Bool baldur_memory_rest(_Bool rest, uint32_t *address, uint32_t *word) __attribute__((weak_import));       // package/BaldurPower
uint32_t baldur_memory_mhz(void) __attribute__((weak_import));
_Bool baldur_panel_saved(void) __attribute__((weak_import));                                // package/BaldurGopDisplay: the display's supply may go off
int baldur_wifi_rest(_Bool rest) __attribute__((weak_import));                              // package/BaldurWifi: 1 rests, 0 works, -1 still on its way
unsigned native_ufs_rest_open(unsigned depth) __attribute__((weak_import));                 // ShengUfs, the storage: a thread. How deep it can rest
const char *native_ufs_rest(unsigned depth, uint32_t *code) __attribute__((weak_import));    // the last core
const char *native_ufs_wake(uint32_t *code) __attribute__((weak_import));
_Bool native_ufs_resting(void) __attribute__((weak_import));
_Bool baldur_bluetooth_rest(_Bool rest, const char **why) __attribute__((weak_import));     // package/BaldurBluetooth: its serial line
_Bool iceland_gpu_rest(void) __attribute__((weak_import));                                  // package/adreno840: its controller stops, before the cores do
_Bool iceland_gpu_keep(const char **why) __attribute__((weak_import));                      // the last core: its settings are noted; WHY not
_Bool iceland_gpu_off(void) __attribute__((weak_import));                                   // then: its clocks and its domain go; false: the domain is still on
const char *iceland_gpu_back(uint32_t *lost) __attribute__((weak_import));                  // the same core afterwards; not nullptr: never use it again
_Bool baldur_llcc_island(void) __attribute__((weak_import));                                // package/BaldurPower: the sound processor's part of the cache is kept
_Bool baldur_dp_live(void);
_Bool baldur_usb_sleeps(void);                                                              // package/BaldurUsb: takes its host down for a sleep
_Bool baldur_usb_used(void);
}

#define LOG(format, ...) IOLog("BALDUR Sleep: " format "\n", ##__VA_ARGS__)

namespace {

using baldur_wake::counter;
constexpr uint32_t kLookMs = 50, kPatience = 3000 / kLookMs, kPingSeconds = 5;
constexpr uint32_t kUnreadMost = 10000;                 // ms in which the power key could not be read: then it wakes up
constexpr uint64_t kDistributor = 0x17000000;           // hwinfo/live.dts, interrupt-controller@17000000
enum Why : int { kStillAsleep = 0, kByKey = 1, kByLimit = 2 };

BaldurPlatformWindow gPon, gCounters, gGic;
bool gKey, gRetain, gNoticed;
bool gDeepWanted, gDeep;                                // baldur-sleep-deep; this sleep
bool gLineWanted, gLine;                                // baldur-sleep-line; this sleep
const char *gLineWrong;
struct {uint32_t alarms, presses, strangers, reserve;} gRang;       // this sleep; reserve: the core's own timer had to come
bool gQuietly;                                          // daily use goes on all night: only what went wrong is worth a line
baldur_idle::Descent gDescent;
volatile uint32_t gListsWanted;                         // baldur-sleep-lists, debug.baldur_sleep_lists
bool gLists, gListsProven;                              // this sleep; the controller has sent the waking list: the memory ran fast afterwards
baldur_lists::Found gFound[baldur_lists::kGoing];       // of kMayGo
bool gLab;                                              // baldur-sleep-lab: debug.baldur_sleep_try is there
char gTryText[480];
baldur_lists::Domains gDomains;                         // the clock domain of every bus
baldur_lists::Tries gTries;                             // this sleep's, with their addresses
unsigned gTried;
struct {uint32_t address, word, before, after; bool in;} gWitness;      // the memory's base request; its clock in MHz around this sleep; in: it was in the lists
struct {
    BaldurPlatformWindow rsc;                           // open from the first sleep with lists on
    const char *wrong;
    unsigned count, taken;
    uint32_t issued[2], completed[2];                   // sleeping, waking: one bit for each request
    bool stayed;                                        // they could not be emptied again
} gSent;
baldur_steps::Steps gSteps;                             // what the last core takes back itself
struct {uint32_t downUs, upUs; bool taken, refused;} gStepped;                          // this sleep's; refused: one was not answered on the way down, so all stand
volatile uint32_t gVotesRest;                           // baldur-sleep-votes, debug.baldur_sleep_votes: groups of SleepKept.h
volatile uint32_t gWatchdogRests;                       // baldur-sleep-watchdog, debug.baldur_sleep_watchdog
struct { bool off; int refused; } gWatchdog;            // this sleep
volatile uint32_t gStoreWanted;                         // baldur-sleep-storage, debug.baldur_sleep_storage
struct {uint32_t level, code, downUs, upUs; const char *wrong; bool rests;} gStore;    // this sleep's
uint32_t gChipSlept;                                    // since the start: sleeps in which the storage's own chip said that it sleeps
const char *gHeldBack;                                  // why the lists are not at the last stage although it is wanted
uint32_t gRadioWay;                                     // SN4's address
BaldurPlatformWindow gWordsWindow;
constinit baldur_words::Page<BaldurPlatformWindow> gWords(gWordsWindow);          // outlives a restart: how far this sleep came
volatile int gBoot = -1;                                // the core that looks
bool gShaded;                                           // this file turned the panel off, so it turns it on again
uint32_t gLevel, gTest, gCount = 1, gGap = 60, gLines, gWeigh;
volatile uint32_t gDark;                                // baldur-sleep-dark, debug.baldur_sleep_after
volatile uint32_t gMax = 120, gUse;                     // baldur-sleep-max, debug.baldur_sleep_most; the level in use, gLevel at most
uint32_t gLimit;                                        // this sleep's
uint32_t gProving;                                      // macOS's own sleeps that were only to prove something
bool gQuiet, gDeadBefore;                               // this sleep: the audio DSP waits for nothing; it had crashed before
uint32_t gKilled;                                       // sleeps in which it crashed
constexpr uint32_t kQuietMs = 800;                      // for the DSP to say that its sensors are off
uint64_t gHz, gBegan, gPinged, gLooked;
uint32_t gAlarm;                                        // seconds, as it was last set
uint32_t gLooks;                                        // this sleep's, after the first
baldur_idle::SleepKey gSleepKey;
uint32_t gUnread, gUnreadMs;
volatile uint32_t gRefused;                             // PSCI answers that were not 0: WFI instead
uint32_t gOff[baldur_idle::kLineWords];                 // the interrupt lines this file has switched off
volatile uint32_t gWoken, gSlept;                       // sleeps of macOS that are over, and those in which the cores really stood still
volatile uint32_t gStayedUp;                            // sleeps, macOS's own too, that asked for the chip's deepest state and never got there
uint32_t gRunsBefore;                                   // the kernel's count of runs when macOS went to sleep
baldur_depth::Look gDepthBefore;                        // the chip's own count then
int gTell;                                              // the test waits on its address

// The power-on block through the arbiter's observer channel, as package/BaldurPlatform/BaldurButtons.cpp finds and reads it.
bool readPon(uint8_t reg, uint8_t *value)
{
    const baldur_pmic::Answer answer = baldur_pmic::exchange(baldur_wake::StillChannel{{gPon, 0}}, baldur_pmic::read(reg));
    if (answer.ok()) *value = uint8_t(answer.data);
    return answer.ok();
}

void findKey()
{
    BaldurPlatformWindow core, map, owners;
    int channel = -1;
    uint32_t owner = 0;
    if (core.open(0x0c400000, 0x3000) && map.open(0x0c403000, 0x8000) && owners.open(0x0c42a000, 0x8000) && core.rd(0) >> 28 == 8)
        for (uint32_t n = 0, count = core.rd(4) & 0x1fff; n < count && n < 0x2000; ++n) {
            if ((map.rd(4 * n) & 0x1fff) != 0x013) continue;
            const uint32_t who = owners.rd(4 * n) & 7;
            if (channel >= 0 && (who || !owner)) continue;
            channel = int(n), owner = who;
        }
    core.close(), map.close(), owners.close();
    uint8_t type = 0, subtype = 0;
    gKey = channel >= 0 && gPon.open(0x0c4c0000 + 0x20 * uint64_t(channel), 0x20) && readPon(0x04, &type) && readPon(0x05, &subtype) &&
           type == 0x01 && subtype == 0x09;
}

// ---- what the kernel asks of the board ----

void flush()
{
    if (&boot_log_flush_now) boot_log_flush_now();
}

// Which requests hold the chip's supplies (SleepRequests.h). The video core's are in the words it shares.
baldur_requests::Chip requests(bool told)
{
    using baldur_requests::Chip;
    constexpr uint32_t kDatabaseBytes = 0x20000;
    BaldurPlatformWindow db, rsc;
    QcomRpmhAsked asked[QCOM_RPMH_ASKED];
    const unsigned count = qcom_rpmh_asked(asked, QCOM_RPMH_ASKED);
    Chip chip = Chip::Unreadable;
    if (db.open(0x81c60000, kDatabaseBytes) && rsc.open(0x18920000, 0x10000))                             // hwinfo/live.dts: cmd-db, rsc@18900000 drv-2
        chip = baldur_requests::survey(db, kDatabaseBytes, rsc, asked, count, [told](const char *text) {
            if (told) LOG("requests: %s", text);
        });
    db.close(), rsc.close();
    if (told)
        LOG("requests: %u addresses asked for by our drivers, %s; display, video and cameras together: mxc %x, mmcx %x, MM1 %x (sent: %x)", count,
            chip == Chip::HeldUp ? "they keep the main supply on" : chip == Chip::MayGoDown ? "NONE of them keeps the main supply on" : "but the controller CANNOT BE READ",
            sm8750_mm_votes[sm8750_mm_sent_index(SM8750_MM_MXC)], sm8750_mm_votes[sm8750_mm_sent_index(SM8750_MM_MMCX)],
            sm8750_mm_votes[sm8750_mm_sent_index(SM8750_MM_MM1)], sm8750_mm_votes[SM8750_MM_SENT_VALID]);
    return chip;
}

void words(const char *text)                            // any core that is alone
{
    if (gWordsWindow.va) gWords.say(text);
}
baldur_away::Away gAway;                                // not back yet; the last one ends the record
bool gRadioLate;
void wordsBegin()                                       // a thread
{
    gWords.begin();
    gAway.begin();
    if (gRadioLate) gAway.another();                    // from before
}
void wordsEnd()
{
    if (gAway.back() && gWordsWindow.va) gWords.forget();
}
// Tells the radio, a thread. True: it rests. It counts as away from before it is asked: a late one ends its part of the record itself.
bool radio(bool rest)
{
    gAway.another();
    const int now = &baldur_wifi_rest ? baldur_wifi_rest(rest) : 0;
    gRadioLate = now < 0;
    if (!gRadioLate) wordsEnd();
    if (gRadioLate) LOG("the radio is still on its way %s after 8 s", rest ? "to its rest" : "back");
    return now > 0;
}
void openWords()                                        // a thread, once
{
    if (!gWordsWindow.open(baldur_words::kPlace, baldur_words::kBytes)) return;
    constexpr uint32_t kSome = 2048;
    char *text = static_cast<char *>(IOMallocData(kSome));
    if (text && gWords.read(text, kSome)) {
        LOG("THE LAST SLEEP DID NOT END. It came so far:");
        for (char *line = text, *end; *line; line = end) {
            for (end = line; *end && *end != '\n'; ++end) {}
            if (*end) *end++ = 0;
            LOG("  %s", line);
        }
    }
    if (text) IOFreeData(text, kSome);
    gWords.forget();
}

// What the chip knew before the sleep and still knows after it (SleepKept.h). For the lab.
struct KeptChip {
    BaldurPlatformWindow gccWindow, gpuCcWindow, tcsrWindow, places[baldur_kept::kCount];
    bool open()                                         // a thread, once
    {
        using namespace baldur_kept;
        if (gccWindow.va) return ready;
        ready = gccWindow.open(kGcc, kGccBytes) && gpuCcWindow.open(kGpuCc, kGpuCcBytes) && tcsrWindow.open(baldur_last_clocks::kTcsr, 0x1000);
        for (unsigned n = 0; ready && n < kCount; ++n) if (!inside(n)) ready = places[n].open(kPlaces[n].at, kPlaces[n].bytes);
        return ready;
    }
    static bool inside(unsigned n) { return baldur_kept::kPlaces[n].needs == baldur_kept::Needs::Nothing || baldur_kept::kPlaces[n].needs == baldur_kept::Needs::Graphics; }
    uint32_t gcc(uint32_t offset) const { return gccWindow.rd(offset); }
    void gcc(uint32_t offset, uint32_t value) const { gccWindow.wr(offset, value); }
    uint32_t tcsr(uint32_t offset) const { return tcsrWindow.rd(offset); }
    uint32_t gpuCc(uint32_t offset) const { return gpuCcWindow.rd(offset); }
    uint32_t rd(unsigned n, uint32_t offset) const
    {
        const baldur_kept::Place &p = baldur_kept::kPlaces[n];
        return !inside(n) ? places[n].rd(offset) : p.needs == baldur_kept::Needs::Graphics ? gpuCc(offset) : gcc(uint32_t(p.at - baldur_kept::kGcc) + offset);
    }
    bool ready = false;
};
KeptChip gKeptChip;
baldur_kept::Seen gKeptSeen[baldur_kept::kCount];
baldur_kept::Found gKeptFound[baldur_kept::kCount];
bool gKeeps;                                            // this sleep is compared
baldur_last_clocks::Seen gLastClocks;                   // the lab: what still ran when the last core let go
baldur_kept::Votes gVotes;
uint32_t gVotesGone, gVotesTaken, gClocksUs;            // gClocksUs: until the engines' clocks ran again
bool gVotesAsked;
bool votesOut()                                         // whether the clocks run again
{
    gVotesGone = baldur_kept::giveVotes(gKeptChip, gVotes);
    const uint64_t from = counter(), most = gHz / 1000;
    bool run = false;
    while (gVotesTaken && !(run = baldur_kept::clocksRun(gKeptChip, gKeptSeen)) && counter() - from < most) {}
    gClocksUs = gVotesTaken ? uint32_t((counter() - from) * 1000000 / gHz) : 0;
    return run || !gVotesTaken;
}
void keptBefore() { baldur_kept::note(gKeptChip, gKeptSeen); }
void keptAfter(bool graphicsOff)                        // on record at once: what is lost may stop the machine as soon as its driver runs again
{
    for (unsigned n = 0; n < baldur_kept::kCount; ++n) {
        gKeptFound[n] = baldur_kept::compare(gKeptChip, gKeptSeen, n, graphicsOff);
        if (!gKeptFound[n].lost && gKeptFound[n].compared == gKeptFound[n].wasRead) continue;
        words(baldur_kept::kPlaces[n].name);
        words(gKeptFound[n].lost ? "  has forgotten its settings" : "  does not answer any more");
    }
}
void keptReport()
{
    unsigned same = 0, unread = 0;
    for (unsigned n = 0; n < baldur_kept::kCount; ++n) {
        const baldur_kept::Found &f = gKeptFound[n];
        if (!f.wasRead) ++unread;
        else if (!f.compared) LOG("after the sleep %s does NOT answer any more: its clock or its domain is off", baldur_kept::kPlaces[n].name);
        else if (!f.lost) ++same;
        else LOG("after the sleep %s has LOST %u of %u settings, the first at +%#x: %#x, now %#x", baldur_kept::kPlaces[n].name, f.lost, f.count, f.first, f.before, f.after);
    }
    if (!gQuietly || same + unread != baldur_kept::kCount)
        LOG("after the sleep %u of %u places know their settings, %u were not read (their clocks stood before it, or the block was switched off for it)", same, baldur_kept::kCount, unread);
}

// The last core as well. If the storage can neither rest nor work on, or does not know afterwards what it knew, nothing may be written any more: the machine stops.
[[noreturn]] void storeLost(const char *when, const char *wrong, uint32_t code)
{
    static char text[200];
    (void)snprintf(text, sizeof text, "STOPPED: the storage, %s: %s (%#x)", when, wrong, code);
    words(text);
    panic("BALDUR Sleep: %s", text);
}
void storeIn()
{
    const uint64_t from = counter();
    gStore.wrong = native_ufs_rest(gStore.level, &gStore.code);
    gStore.downUs = uint32_t((counter() - from) * 1000000 / gHz);
    gStore.rests = !gStore.wrong;
    if (gStore.wrong && native_ufs_resting()) storeLost("on its way to rest", gStore.wrong, gStore.code);
}
void storeOut()
{
    if (!gStore.rests) return;
    const uint64_t from = counter();
    uint32_t code = 0;
    if (const char *wrong = native_ufs_wake(&code)) storeLost("after its rest", wrong, code);
    if (gStore.code & 16) ++gChipSlept;
    gStore.upUs = uint32_t((counter() - from) * 1000000 / gHz);
}

// The graphics block hangs on the chip's main supply. Its stop is asked for only when that supply may go, and it is noted by the same core that sends the lists.
struct { bool asked, rests, off; const char *why; uint32_t lost; } gGraphics;
void graphicsIn()
{
    if (gGraphics.asked) gGraphics.rests = iceland_gpu_keep(&gGraphics.why);
}
void graphicsOut()
{
    if (!gGraphics.rests) return;
    const char *const wrong = iceland_gpu_back(&gGraphics.lost);
    if (!wrong) return;
    // Its address unit would let it read and write anywhere: like the storage, it must not run again.
    static char text[160];
    (void)snprintf(text, sizeof text, "STOPPED: the graphics block, after its rest: %s", wrong);
    words(text);
    panic("BALDUR Sleep: %s", text);
}

// Bluetooth's serial line loses its clock with that supply, and whatever the controller sends then. A thread asks before and after.
struct { bool asked, rests; const char *why; } gSerial;

// How far the sleeping list may go this time.
uint32_t stageNow(const QcomRpmhAsked *asked, unsigned count)
{
    gHeldBack = nullptr;
    if (!gListsProven) return 1;
    const uint32_t wanted = gListsWanted;
    if (wanted < baldur_lists::kLast) return wanted;
    bool way = !gRadioWay;                              // unknown: then it may stand
    for (unsigned i = 0; i < count; ++i) way = way || (asked[i].address == gRadioWay && (!asked[i].acknowledged || asked[i].value & baldur_lists::kTraffic));
    // The charger's processor asks for its own way to the memory only when it wakes up from a sleep of its own. It does that every few seconds for some 20 ms.
    bool charger = baldur_depth::chargerSleeps();
    for (unsigned n = 0; !charger && n < 1000; ++n) IODelay(100), charger = baldur_depth::chargerSleeps();
    gHeldBack = baldur_lists::last({gStore.rests && gStore.level > 1, !way, &baldur_llcc_island && baldur_llcc_island(), gGraphics.rests, gSerial.rests, charger, gVotes.known,
                                    &baldur_panel_saved && baldur_panel_saved(), gLine});
    return gHeldBack ? baldur_lists::kLast - 1 : baldur_lists::reach(wanted, gStore.code & 16);
}

// The last core, all others stopped, interrupts masked. A driver that was stopped in the middle of a request still has the turn: then there are no lists.
void listsIn()
{
    gSent.wrong = nullptr;
    gSent.count = gSent.taken = 0;
    gSent.stayed = false;
    gSent.issued[0] = gSent.issued[1] = gSent.completed[0] = gSent.completed[1] = 0;
    static QcomRpmhAsked asked[QCOM_RPMH_ASKED];
    static baldur_lists::Lists lists;
    if (!gDeep) gSent.wrong = "not in the deepest state";
    else if (__atomic_load_n(&sm8750_rpmh_drv2_owner, __ATOMIC_ACQUIRE)) gSent.wrong = "a driver was stopped while it had the turn";
    else {
        const unsigned count = qcom_rpmh_asked(asked, QCOM_RPMH_ASKED);
        baldur_lists::compose(asked, count, gFound, stageNow(asked, count), lists, gSteps);
        gWitness.in = !gListsProven && baldur_lists::witness(gWitness.address, gWitness.word, baldur_memory::kLeftMemory, lists);
        gTried = gListsProven && gLine ? baldur_lists::apply(gTries, asked, count, lists, gSteps) : 0;
        gSent.wrong = baldur_lists::fill(gSent.rsc, lists, gDomains);
        if (!gSent.wrong) gSent.count = lists.count, gSent.taken = lists.taken;
    }
}

// The very last thing before the core goes, and the first when it is back for good: its looks in between need nothing of it.
void stepsIn()
{
    const uint64_t from = counter();
    gStepped.taken = baldur_steps::down(gSent.rsc, gSteps, [] { IODelay(10); });
    gStepped.refused = !gStepped.taken;
    gStepped.downUs = uint32_t((counter() - from) * 1000000 / gHz);
}
void stepsOut()
{
    if (!gStepped.taken) return;
    const uint64_t from = counter();
    (void)baldur_steps::up(gSent.rsc, gSteps, [] { IODelay(10); });
    gStepped.upUs = uint32_t((counter() - from) * 1000000 / gHz);
}

void listsOut()
{
    if (!gSent.count) return;
    const uint32_t slots[2] = {baldur_lists::kSleeping, baldur_lists::kWaking};
    for (unsigned n = 0; n < 2; ++n) {
        gSent.issued[n] = baldur_lists::marked(gSent.rsc, slots[n], gSent.count, baldur_lists::kIssued);
        gSent.completed[n] = baldur_lists::marked(gSent.rsc, slots[n], gSent.count, baldur_lists::kCompleted);
    }
    gSent.stayed = !baldur_lists::clear(gSent.rsc, qcom_rsc_layout(gSent.rsc.rd(0)));
}

// BODY(copy, bytes): with the command database, which knows every request by its name.
template <typename Body> void withNames(Body body)
{
    constexpr uint32_t kDatabaseBytes = 0x20000;
    BaldurPlatformWindow db;
    uint8_t *copy = static_cast<uint8_t *>(IOMallocData(kDatabaseBytes));
    if (copy && db.open(0x81c60000, kDatabaseBytes)) {
        for (uint32_t at = 0; at < kDatabaseBytes; at += 4) *reinterpret_cast<uint32_t *>(copy + at) = db.rd(at);
        body(copy, kDatabaseBytes);
    }
    db.close();
    if (copy) IOFreeData(copy, kDatabaseBytes);
}
baldur_requests::Standing leftAt(uint32_t address)      // by the boot program
{
    const uint32_t commands = gSent.rsc.rd(0x0c) >> 27 & 0x1f;
    return baldur_requests::standing(address, nullptr, 0, gSent.rsc, qcom_rsc_layout(gSent.rsc.rd(0)), commands <= 16 ? commands : 0);
}

void openLists()            // a thread
{
    if (!gSent.rsc.open(0x18920000, 0x10000)) {
        gLists = false, LOG("the power controller cannot be reached: no lists");
        return;
    }
    memset(&gDomains, QCOM_RPMH_NO_DOMAIN, sizeof gDomains);                                   // until the database has told: each by itself
    withNames([](const uint8_t *names, uint32_t bytes) {
        if (const int wrong = qcom_cmd_db_bus_domains(names, bytes, gDomains.of)) LOG("the lists: the database does not tell the buses' clock domains (%d)", wrong);
        for (unsigned n = 0; n < baldur_lists::kGoing; ++n) {
            QcomRpmhResource found = {};
            if (qcom_cmd_db_find(names, bytes, baldur_lists::kMayGo[n].name, &found) != QcomRpmhOk) continue;
            const uint32_t address = found.address + baldur_lists::kMayGo[n].part;
            const baldur_requests::Standing s = leftAt(address);
            gFound[n] = {address, s.from == baldur_requests::From::Boot ? s.value : 0};
            LOG("the lists: %s at %05x, the boot program asked for %08x", baldur_lists::kMayGo[n].name, gFound[n].address, gFound[n].left);
        }
        QcomRpmhResource way = {};
        if (qcom_cmd_db_find(names, bytes, "SN4", &way) == QcomRpmhOk) gRadioWay = way.address;
    });
}

void openTries()            // a thread
{
    if (const char *wrong = baldur_lists::parse(gTryText, gTries)) LOG("the lab's words: %s", wrong);
    if (!gTries.count) return;
    withNames([](const uint8_t *names, uint32_t bytes) {
        for (unsigned n = 0; n < gTries.count; ++n) {
            baldur_lists::Try &t = gTries.all[n];
            QcomRpmhResource found = {};
            if (qcom_cmd_db_find(names, bytes, t.name, &found) != QcomRpmhOk) {
                LOG("the lab: there is no %s", t.name);
                continue;
            }
            t.address = found.address + t.at;
            const baldur_requests::Standing s = leftAt(t.address);
            if (!t.given && s.from == baldur_requests::From::Boot) t.given = true, t.awake = s.value;
            LOG("the lab: %s at %05x asleep %08x, awake %08x%s", t.name, t.address, t.asleep, t.awake, t.given ? "" : " (as our drivers asked, or not at all)");
        }
    });
}

void before()               // a thread; the last chance to say something
{
    if (gDeep && requests(false) != baldur_requests::Chip::HeldUp) {
        gDeep = false;
        LOG("not that deep this time: no request of ours keeps the main supply on, and without it our timer would not wake the tablet");
    }
    gRang = {};
    gLineWrong = nullptr;
    if (gLists && !gSent.rsc.va) openLists();
    gTries.count = gTried = 0;
    gSteps = {}, gStepped = {};
    if (gLists && gLab && gListsProven) openTries();
    if (gWordsWindow.va) wordsBegin(), words("a sleep begins, the radio is first");
    (void)radio(true);
    if (gRadioLate) gDeep = false, LOG("not that deep this time: nobody knows how much of the radio's link is still on");
    if (gDeep && !baldur_idle_coordinate(true)) gDeep = false, LOG("not that deep this time: which core takes the chip along is not left to us");
    gStore = {};
    gStore.level = __atomic_load_n(&gStoreWanted, __ATOMIC_ACQUIRE);
    if (gStore.level && !(gStore.level = &native_ufs_rest_open ? native_ufs_rest_open(gStore.level) : 0)) LOG("the storage cannot rest: its driver does not know how, or its registers cannot be reached");
    if (gWordsWindow.va) {
        char text[160];
        (void)snprintf(text, sizeof text, "a sleep in %s, storage %u, lists %u%s; the cores stop", gDeep ? "the deepest state" : gRetain ? "retention" : "WFI",
                       gStore.level, gLists ? gListsWanted : 0, gListsProven ? " (proven)" : "");
        words(text);
    }
    const bool readable = gDeep && gLists && gKeptChip.open();
    gKeeps = gLab && readable;
    gVotes = {};
    gVotesGone = gVotesTaken = gClocksUs = 0;
    gVotesAsked = readable;
    gGraphics = {};
    const bool all = gDeep && gLists && gListsProven && gListsWanted >= baldur_lists::kLast;       // then the main supply may go
    gGraphics.asked = all && &iceland_gpu_rest && &iceland_gpu_keep && &iceland_gpu_off && &iceland_gpu_back;
    if (gGraphics.asked && !iceland_gpu_rest()) LOG("the graphics block does not come to rest");
    gSerial = {};
    gSerial.asked = all && &baldur_bluetooth_rest;
    gSerial.rests = !&baldur_bluetooth_rest || (all && baldur_bluetooth_rest(true, &gSerial.why));
    gWitness = {};
    if (&baldur_memory_rest && !baldur_memory_rest(true, &gWitness.address, &gWitness.word)) LOG("the memory keeps its clock: its driver does not lead it");
    LOG("all cores stop now, waiting in %s; power key %s%s, limit %u s", gDeep ? "the chip's deepest state" : gRetain ? "retention" : "WFI",
        gKey ? "watched" : "NOT readable", gLine ? " and on the wake line" : "", gLimit);
    flush();
}

// Every device's interrupt line at the distributor, and later exactly those again. The kernel's own interrupts are not among them.
void lines(bool off)
{
    for (uint32_t word = 1; word < gLines; ++word) {
        if (off) {
            const uint32_t on = baldur_idle::deviceLines(word, gGic.rd(0x100 + 4 * word));      // GICD_ISENABLER
            gOff[word] |= on;
            if (on) gGic.wr(0x180 + 4 * word, on);                                              // GICD_ICENABLER
        } else {
            if (gOff[word]) gGic.wr(0x100 + 4 * word, gOff[word]);
            gOff[word] = 0;
        }
    }
    for (unsigned n = 0; n < 10000 && gGic.rd(0) >> 31; ++n) __asm__ volatile("isb");            // GICD_CTLR.RWP: it has arrived
}

baldur_probe::Probe gProbe;                             // the lab: debug.baldur_sleep_probe
void restartHere()
{
    register uint64_t x0 __asm__("x0") = 0x84000009;                                            // PSCI SYSTEM_RESET, as BaldurPowerOff.cpp
    __asm__ volatile("dsb sy\n\tsmc #0\n\tisb" : "+r"(x0)::"x1", "x2", "x3", "x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11", "x12", "x13", "x14",
                     "x15", "x16", "x17", "cc", "memory");
}

struct Firmware {
    int32_t suspend(uint32_t state) const
    {
        const uint64_t went = counter();
        register uint64_t x0 __asm__("x0") = 0xc4000001;                                        // PSCI CPU_SUSPEND
        register uint64_t x1 __asm__("x1") = state;
        register uint64_t x2 __asm__("x2") = 0;
        register uint64_t x3 __asm__("x3") = 0;
        __asm__ volatile("dsb sy\n\tsmc #0\n\tisb" : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3)::"x4", "x5", "x6", "x7", "x8", "x9", "x10", "x11",
                         "x12", "x13", "x14", "x15", "x16", "x17", "cc", "memory");
        if (state == baldur_idle::kChipUs.power && gProbe.returned(counter() - went, gHz)) restartHere();
        return int32_t(x0);
    }
    bool pending() const
    {
        uint64_t some;
        __asm__ volatile("mrs %0, isr_el1" : "=r"(some));
        return some & 0x1c0;
    }
    void pause() const {for (unsigned n = 0; n < 10; ++n) baldur_wake::StillChannel::microsecond();}
};

// One core, interrupts masked: returns with one pending. These states come back like a function, the core's own is whole.
// Without baldur-sleep-deep the boot core only ever takes WFI: with all eight in a PSCI suspend the hypervisor may hold the whole machine for
// suspended, its own watchdog included. A precaution, not a finding: what stopped test 54 was a panic in the kernel's half, before any core stood still.
void wait(int cpu)
{
    __asm__ volatile("dsb sy" ::: "memory");
    if (gDeep || (gRetain && cpu != gBoot)) {
        if (!(gDeep ? gDescent.go(uint32_t(cpu), gBoot, Firmware{}) : Firmware{}.suspend(baldur_idle::kSmallUs.power))) return;
        (void)__atomic_add_fetch(&gRefused, 1, __ATOMIC_RELAXED);
    }
    __asm__ volatile("wfi\n\tisb" ::: "memory");
}

uint32_t limitNow() { return baldur_idle::sleepLimit(gLimit, gKey, gUnreadMs, kUnreadMost); }
uint32_t alarmIn(uint64_t now) { return gAlarm = baldur_idle::alarmIn(limitNow(), (now - gBegan) / gHz, !gWatchdog.off); }
uint32_t reserveMs() { return (gAlarm + baldur_idle::kReserve) * 1000; }

void lineOff()
{
    baldur_wake::deliver(gGic, false);
    if (!baldur_wake::disarm()) gLineWrong = "not all of it could be put back";
    gLine = false;
}

// Who ended the wait? Somebody else's interrupt on the same line cannot be answered here: then it is switched off and the looks come often again.
void lineRang(uint64_t now)
{
    uint32_t rang = baldur_wake::came();
    if (!rang && !baldur_wake::up(gGic)) {
        gRang.reserve += now - gLooked >= uint64_t(reserveMs() - kLookMs) * gHz / 1000;
        return;
    }
    if (!rang) {
        for (unsigned n = 0; n < 10; ++n) Firmware{}.pause();                                   // it may just be falling
        if (baldur_wake::up(gGic) && !(rang = baldur_wake::came()) && ++gRang.strangers >= 3) {
            gLineWrong = "somebody else's interrupt stays on it";
            gDeep = false;
            lineOff();
            return;
        }
    }
    if (rang & baldur_wake::Key) ++gRang.presses, gSleepKey.rang();
    if (rang & baldur_wake::Alarm) ++gRang.alarms;
    if ((rang & baldur_wake::Alarm) && !baldur_wake::next(alarmIn(now))) gLineWrong = "the alarm could not be set again", gDeep = false, lineOff();
}

int look(bool first, uint32_t *wait)
{
    const uint64_t now = counter();
    if (first) {
        gBoot = cpu_number();
        gBegan = now;
        gLooks = 0;
        gSleepKey.begin();
        gUnread = gUnreadMs = 0;
        gWatchdog = {};                                 // it runs until it is switched off below
        if (gLine) {
            gLineWrong = baldur_wake::arm(alarmIn(now), gKey);
            if (gLineWrong) gLine = gDeep = false;      // the deepest state only with both alarms
            else baldur_wake::deliver(gGic, true);
        }
        gWitness.before = &baldur_memory_mhz ? baldur_memory_mhz() : 0;
        words("alone");
        if (gKeeps || (gVotesAsked && gVotesRest)) keptBefore();
        if (gStore.level) storeIn(), words(gStore.rests ? "the storage rests" : gStore.wrong);
        if (gVotesAsked) baldur_kept::noteVotes(gKeptChip, gVotes);
        if (gLists) graphicsIn(), listsIn(), words(gSent.wrong ? gSent.wrong : gHeldBack ? gHeldBack : "the lists are in");
        // Everybody who has one of these clocks rests only in the last stage, which SleepLists.h's last() has just found ready. The graphics block's PLL hangs on
        // one of the votes, so it goes first.
        if (gGraphics.rests && !gSent.wrong && !gHeldBack) gGraphics.off = iceland_gpu_off(), words(gGraphics.off ? "the graphics block is off" : "the graphics domain is STILL on");
        if (gGraphics.asked && !gSent.wrong && !gHeldBack && gVotesRest) gVotesTaken = baldur_kept::takeVotes(gKeptChip, gVotes, gVotesRest);
        if (gSteps.count && !gSent.wrong && !gHeldBack) stepsIn(), words(gStepped.taken ? "its own requests are back" : "a request of its own is NOT answered");
        if (gLab && gKeptChip.ready) IODelay(20), baldur_last_clocks::note(gKeptChip, gLastClocks);       // last of all: some clocks only end with a request
    } else {
        if (++gLooks <= 3) words("a look");             // the first alarm, or the hypervisor's time, has woken the core
        if (gProbe.at(baldur_probe::Looks)) restartHere();
        if (gLine) lineRang(now);
        if (gProbe.at(baldur_probe::AlarmSet)) restartHere();
    }
    gLooked = now;
    if (first || now - gPinged >= kPingSeconds * gHz) {
        boot_reset_watchdog_ping();
        gPinged = now;
    }
    // Only where the wake controller rings by itself: whoever waits for the core's own timer needs the watchdog's help should it not come.
    if (first && gDeep && gLine && __atomic_load_n(&gWatchdogRests, __ATOMIC_ACQUIRE)) {
        gWatchdog.refused = boot_reset_watchdog_sleep_suspend();
        gWatchdog.off = !gWatchdog.refused;
        words(gWatchdog.off ? "the watchdog is off" : "the watchdog could NOT be switched off");
    }
    uint8_t levels = 0;
    if (gKey && !readPon(0x10, &levels)) ++gUnread, gUnreadMs += *wait;
    else if (gKey && gSleepKey.look(levels & 0x80, kPatience)) return kByKey;
    const uint32_t limit = limitNow();
    if (limit && now - gBegan >= limit * gHz) return kByLimit;
    *wait = gLine && !(gKey && gSleepKey.watching()) ? reserveMs() : kLookMs;
    return kStillAsleep;
}

void awake(int)
{
    words("somebody woke it");
    if (gWatchdog.off) boot_reset_watchdog_sleep_resume();      // from here on a hang ends by itself again
    stepsOut();                                         // before anything that lives on them is touched
    // The other cores still stand: whatever the memory's clock is now, nobody but the controller has asked for it.
    for (unsigned n = 0; n < 200 && &baldur_memory_mhz; ++n) {
        gWitness.after = baldur_memory_mhz();
        if (!gWitness.in || gWitness.after >= baldur_lists::kFast) break;
        Firmware{}.pause();
    }
    if (gLists) listsOut();
    if (!votesOut()) words("the serial blocks' clocks do NOT run again");       // before anybody uses a clock again
    if (gVotesGone) words("clock votes were gone, given again");
    storeOut();
    if (gKeeps) keptAfter(gGraphics.off);                             // before anything is brought back: what the supply took away
    graphicsOut();
    words("the storage is back, the other cores follow");
    boot_reset_watchdog_ping();                         // the thread that pings has up to 10 s of its own waiting left
    if (gLine) lineOff(), gLine = true;                 // for the report
}

const baldur_sleep_board kBoard = {sizeof kBoard, kBoardVersion, before, lines, wait, look, awake, baldur_wake::kIntid};

// ---- around it ----

// How often the always-on block, CX and the memory have slept (ram@c3f0000, read only): whether a sleep reached the chip or only the cores.
void counters(const char *when)
{
    if (!gCounters.va) return;
    uint32_t v[3][2];
    for (unsigned n = 0; n < 3; ++n) v[n][0] = gCounters.rd(0x48 + 32 * n), v[n][1] = gCounters.rd(0x4c + 32 * n);
    LOG("%s: slept so far %.4s %u, %.4s %u, %.4s %u", when, reinterpret_cast<const char *>(&v[0][0]), v[0][1],
        reinterpret_cast<const char *>(&v[1][0]), v[1][1], reinterpret_cast<const char *>(&v[2][0]), v[2][1]);
}

// BEFORE: the chip's count when it began.
int report(const baldur_depth::Look &before)
{
    baldur_sleep_told t = {};
    baldur_sleep_last(&t, sizeof t);
    if (t.why >= 0 && &baldur_battery_slept) baldur_battery_slept();
    uint64_t ns = 0;
    absolutetime_to_nanoseconds(t.slept, &ns);
    static const char *const kNot[] = {"the kernel has no board or a core no thread", "a core stayed busy", "a core did not answer"};
    if (gKeeps && t.why >= 0) keptReport();
    if (gLastClocks.taken && t.why >= 0) {
        LOG("at the last moment: power domains %#x (1 PCIe 0, 2 its PHY, 4 storage, 8 its PHY, 0x10 USB, 0x20 its PHY), PLLs %#x (0 1 4 7 9), references %#x (PCIe 0, USB 3, storage, USB 2), clocks that ran:",
            gLastClocks.domains, gLastClocks.plls, gLastClocks.references);
        char text[160];
        for (unsigned from = 0; baldur_last_clocks::row(gLastClocks, from, text, sizeof text);) LOG("  ran:%s", text);
        gLastClocks.taken = false;
    }
    const baldur_depth::Look after = baldur_depth::look();
    const bool up = t.why >= 0 && gDeep && baldur_depth::stayedUp(before.block && after.block, before.slept, after.slept);
    if (up) (void)__atomic_add_fetch(&gStayedUp, 1, __ATOMIC_ACQ_REL);
    if (t.why >= 0 && !t.missing && !gRang.reserve && !gLineWrong && !(gGraphics.lost && !gGraphics.off) && gQuietly && !up) return t.why;
    if (up) LOG("the chip NEVER went into its deepest state in this sleep: it proves nothing about the way back from there");
    if (t.why < 0)
        LOG("sleep %u did NOT happen: %s (cores %#x; %u us, %u us)", t.runs, kNot[t.why >= -3 ? -t.why - 1 : 0], t.missing, t.park_us, t.stop_us);
    else
        LOG("sleep %u over after %llu ms by %s: %u looks (%u unread), %u early (%u strays, last line %u), other cores %u strays, woken %u times, %u refusals; "
            "stopped in %u + %u us, back in %u us%s", t.runs, ns / 1000000, t.why == kByKey ? "the power key" : "the time limit", t.looks, gUnread,
            t.early, t.taken, t.line, t.stray, t.woken, gRefused, t.park_us, t.stop_us, t.back_us, t.missing ? ", NOT all of them" : "");
    if (t.why >= 0 && t.missing) LOG("cores %#x did not come back", t.missing);
    if (gWatchdog.off || gWatchdog.refused) LOG("the hypervisor's watchdog %s (%d)", gWatchdog.off ? "was off in this sleep and is armed again" : "could NOT be switched off", gWatchdog.refused);
    if (gLine || gLineWrong)
        LOG("wake line: %u alarms, %u presses, the core's own timer had to come %u times%s%s", gRang.alarms, gRang.presses, gRang.reserve, gLineWrong ? "; " : "",
            gLineWrong ? gLineWrong : "");
    if (gDeep) LOG("the chip's deepest state: granted %u times so far, %u times a core below was still up, last other answer %d", gDescent.chip,
                   gDescent.denied, gDescent.refusal);
    if (gLists && gSent.wrong) LOG("the controller's lists: left empty, %s", gSent.wrong);
    else if (gLists)
        LOG("the controller's lists: %u requests in each, %u of them taken away asleep; sleeping: sent %#x, answered %#x; waking: sent %#x, answered %#x%s", gSent.count,
            gSent.taken, gSent.issued[0], gSent.completed[0], gSent.issued[1], gSent.completed[1], gSent.stayed ? "; NOT emptied again" : "");
    if (gVotesGone) LOG("after the sleep clock votes were GONE and given again: words %#x", gVotesGone);
    if (gVotesTaken) LOG("%u clock votes were taken back for the sleep; the serial blocks' clocks ran again after %u us", gVotesTaken, gClocksUs);
    if (gLists && gHeldBack) LOG("the lists: stage %u at most this time, %s", baldur_lists::kLast - 1, gHeldBack);
    if (gStore.rests && (!gQuietly || gStore.downUs + gStore.upUs > 20000))
        LOG("the storage rested: its link %s, %u of its power domains gone%s%s; down in %u us, up in %u us", gStore.code & 1 ? "had gone to sleep by itself" : "sent to sleep",
            gStore.code >> 1 & 3, gStore.code & 8 ? ", its reference clock too" : "", gStore.code & 16 ? ", its chip asleep" : "", gStore.downUs, gStore.upUs);
    else if (gStore.wrong) LOG("the storage did NOT rest: %s (%#x)", gStore.wrong, gStore.code);
    if (gStore.rests && gStore.code >> 8) LOG("the storage's chip would NOT sleep: it said %#x (sense key, code, qualifier; 0xf....: its status)", gStore.code >> 8);
    if (gGraphics.rests && (!gQuietly || !gGraphics.off))
        LOG("the graphics block rested, its domain %s; %u of its settings had to be written again", gGraphics.off ? "off" : "STILL ON", gGraphics.lost);
    else if (gGraphics.asked && !gGraphics.rests) LOG("the graphics block did NOT rest: %s", gGraphics.why);
    if (gSerial.asked && !gSerial.rests) LOG("Bluetooth's serial line did NOT rest: %s", gSerial.why);
    if (gTries.count) LOG("the lab: %u of %u words went into the lists and the steps", gTried, gTries.count);
    if (gSteps.count) LOG("the last core's own requests: %u %s, %u us; given again in %u us%s", gSteps.count, gStepped.taken ? "taken back" : gStepped.refused ? "NOT taken back, no answer" :
                          "not touched", gStepped.downUs, gStepped.upUs, gSteps.silent ? ", some WITHOUT an answer" : "");
    if (!gQuietly || gWitness.in) LOG("the memory ran at %u MHz when the cores went and at %u when they came back", gWitness.before, gWitness.after);
    if (gLists && !gSent.wrong) {
        if (gWitness.in) {
            const auto said = baldur_lists::said(gWitness.before, gWitness.after);
            gListsProven = said == baldur_lists::Said::Sent;
            LOG("the witness, the memory at its high clock: the controller %s", gListsProven ? "has SENT the waking list" :
                said == baldur_lists::Said::Nothing ? "sent NOTHING" : "cannot be judged, it was fast before");
        }
        if (gSent.stayed) gListsProven = false;
    }
    return t.why;
}

// A time at which macOS wants to be awake (WakeDate.h). It hands it over whenever that changes, on a thread of its own.
int64_t gWanted;                                        // seconds since 1970, 0: none
IOReturn wanted(OSObject *, const OSSymbol *, OSObject *value, uintptr_t)
{
    const OSData *data = OSDynamicCast(OSData, value);
    if (!data || data->getLength() != sizeof(IOPMCalendarStruct)) return kIOReturnBadArgument;
    const auto *at = static_cast<const IOPMCalendarStruct *>(data->getBytesNoCopy());
    const int64_t seconds = baldur_idle::secondsOf({at->year, at->month, at->day, at->hour, at->minute, at->second});
    if (seconds != __atomic_exchange_n(&gWanted, seconds, __ATOMIC_ACQ_REL))
        LOG("macOS wants to be awake %s (%04u-%02u-%02u %02u:%02u:%02u UTC)", seconds ? "at a certain time" : "at no certain time any more", at->year, at->month, at->day,
            at->hour, at->minute, at->second);
    return kIOReturnSuccess;
}
void hearDates()
{
    IOPMrootDomain *root = IOService::getPMRootDomain();
    const OSSymbol *settings[] = {OSSymbol::withCString(kIOPMSettingAutoWakeCalendarKey), nullptr};
    static OSObject *handle;
    const IOReturn said = root && settings[0] ? root->registerPMSettingController(settings, wanted, root, 0, &handle) : kIOReturnNotReady;
    if (said) LOG("macOS cannot say when it wants to be awake (%#x)", said);
    OSSafeReleaseNULL(settings[0]);
}

// Around every sleep, whoever begins it: the audio DSP's sensors, and with them how long it may last.
void rest(bool proving)
{
    gDeadBefore = &baldur_sensors_dead && baldur_sensors_dead();
    gQuiet = !&baldur_sensors_rest || baldur_sensors_rest(true, kQuietMs);
    gLimit = baldur_idle::sleepMost(__atomic_load_n(&gMax, __ATOMIC_ACQUIRE), proving, gQuiet, baldur_screen_cover_wanted());
    if (!gQuiet) LOG("the audio DSP's sensors do not come to rest: %u s at most", gLimit);
    clock_sec_t now = 0;
    clock_usec_t rest = 0;
    clock_get_calendar_microtime(&now, &rest);
    const uint32_t until = baldur_idle::untilDate(__atomic_load_n(&gWanted, __ATOMIC_ACQUIRE), int64_t(now));
    if (until && baldur_idle::atMost(gLimit, until) != gLimit) LOG("macOS wants to be awake at a certain time: %u s at most", until);
    gLimit = baldur_idle::atMost(gLimit, until);
}
void rested()
{
    (void)baldur_idle_coordinate(false);
    if (&baldur_memory_rest) (void)baldur_memory_rest(false, nullptr, nullptr);
    words("the memory's driver leads again, Bluetooth's line is next");
    const char *why = nullptr;
    if (gSerial.asked && !baldur_bluetooth_rest(false, &why)) LOG("Bluetooth's serial line: %s", why);
    words("Bluetooth's line is back, the radio is next");
    (void)radio(false);
    words(gRadioLate ? "the radio is still on its way, the sensors are next" : "the radio is back, the sensors are next");
    if (&baldur_sensors_rest) (void)baldur_sensors_rest(false, 0);
    wordsEnd();
    if (gDeadBefore || !&baldur_sensors_dead || !baldur_sensors_dead()) return;
    ++gKilled;
    LOG("the audio DSP has CRASHED in this sleep (%s before it)", gQuiet ? "quiet" : "not quiet");
}

// Level 1: nobody but the board knows. The calendar is told, sockets and programs see a tablet that was slow for a while.
int alone(bool retain, bool deep, bool line, bool lists = false)
{
    gRetain = retain;
    gDeep = deep;
    gLine = line;
    gLists = lists;
    if (!gQuietly) counters("before");
    const baldur_depth::Look before = baldur_depth::look();
    const int why = baldur_sleep_run(nullptr, nullptr);
    clock_wakeup_calendar();
    if (why == kByKey) baldur_screen_open("the power key");
    const uint32_t up = gStayedUp;
    (void)report(before);
    if (gQuietly && gStayedUp == up) return why;
    baldur_depth::tell(before, baldur_depth::look());
    counters("after");
    flush();
    return why;
}

// The next sleep of level 1, as deep as the ones before it have proven safe. False: it did not happen.
uint32_t gProofs, gAlone;                               // since the start: sleeps in a row that the power chips' clock ended; all of them
baldur_idle::TestSleep nextStep()
{
    return baldur_idle::nextSleep(gAlone, {gDeepWanted, gLineWanted, gListsWanted != 0}, gProofs, gDescent.chip != 0);
}
bool proven() {return gProofs >= baldur_idle::kProofs;}
int next(const baldur_idle::TestSleep &step)
{
    rest(!gTest && gDeepWanted && !step.deep);
    ++gAlone;
    const int why = alone(step.retain, step.deep, step.line, step.lists);
    gProofs = baldur_idle::proven(gProofs, step.line, why >= 0, {gRang.alarms, gRang.reserve, gLineWrong != nullptr});
    rested();
    return why;
}

void shade(bool dark)
{
    if (!&baldur_screen_idle) return;
    if (dark && !gShaded && baldur_screen_lit()) gShaded = true, baldur_screen_idle(true);
    else if (!dark && gShaded) gShaded = false, baldur_screen_idle(false);
}

uint32_t runs()
{
    baldur_sleep_told t = {};
    baldur_sleep_last(&t, sizeof t);
    return t.runs;
}

// Levels 2 and 3: macOS's own sleep. On the power management's thread. "Has powered on" also comes when macOS changed its mind on the way,
// before any core stopped: that is no sleep, and must not look like one in the log.
IOReturn changed(void *, void *, UInt32 message, IOService *, void *, vm_size_t)
{
    switch (message) {
    case kIOMessageSystemWillSleep:
        LOG("macOS goes to sleep");
        shade(true);
        counters("before");
        iceland_gpu_sleep(true);
        gNoticed = true;
        gRunsBefore = runs();
        gDepthBefore = baldur_depth::look();
        gLine = gLineWanted;
        gRetain = gUse >= 3;
        gDeep = gRetain && gDeepWanted && proven();
        gLists = gDeep && gListsWanted && gDescent.chip;
        {
            const bool proving = gUse >= 3 && baldur_idle::stillProving({gDeepWanted, gLineWanted, gListsWanted != 0}, gProofs, gDescent.chip != 0, gListsProven, gProving);
            gProving += proving;
            rest(proving);
        }
        flush();
        break;
    case kIOMessageSystemWillNotSleep:
        LOG("macOS stays awake after all");
        gNoticed = false;
        rested();
        iceland_gpu_sleep(false);
        shade(false);
        break;
    case kIOMessageSystemHasPoweredOn:
        if (!gNoticed) break;
        gNoticed = false;
        iceland_gpu_sleep(false);
        shade(false);
        if (runs() == gRunsBefore) {
            LOG("macOS woke up again on its way: the cores were never stopped");
        } else {
            LOG("macOS is awake again");
            const int why = report(gDepthBefore);
            baldur_depth::tell(gDepthBefore, baldur_depth::look());
            if (why == kByKey) baldur_screen_open("the power key");
            if (why >= 0) (void)__atomic_add_fetch(&gSlept, 1, __ATOMIC_ACQ_REL);
            gProofs = baldur_idle::proven(gProofs, gLineWanted, why >= 0, {gRang.alarms, gRang.reserve, gLineWrong != nullptr});
        }
        rested();
        counters("after");
        (void)__atomic_add_fetch(&gWoken, 1, __ATOMIC_ACQ_REL);
        thread_wakeup(&gTell);
        flush();
        break;
    default: break;
    }
    return kIOReturnSuccess;
}

// Asks macOS to sleep and waits until that is over. FORCED: also if pmset forbids it, for a test. False: it did not sleep.
bool askMacOS(bool forced)
{
    IOPMrootDomain *root = IOService::getPMRootDomain();
    const uint32_t seen = gWoken, slept = gSlept;
    if (!root) return false;
    baldur_sleep_force(forced);
    (void)root->receivePowerNotification(kIOPMSleepNow);
    // Its applications have 30 s to agree, the drivers as long; time asleep does not count here.
    for (unsigned n = 0; n < 240 && gWoken == seen; ++n) {
        assert_wait_timeout(&gTell, THREAD_UNINT, 500, NSEC_PER_MSEC);
        if (gWoken != seen) (void)clear_wait(current_thread(), THREAD_AWAKENED);
        thread_block(THREAD_CONTINUE_NULL);
    }
    baldur_sleep_force(false);
    if (gWoken != seen) return gSlept != slept;
    LOG("macOS did not sleep within 2 min: assertions cpu %u, display %u; pmset -g assertions says who",
        root->getPMAssertionLevel(kIOPMDriverAssertionCPUBit), root->getPMAssertionLevel(kIOPMDriverAssertionPreventDisplaySleepBit));
    flush();
    return false;
}

constexpr uint32_t kSettleMs = 5000;                    // after the panel: what the battery gives still falls
baldur_idle::Weighed gWeighed[baldur_idle::kWeighedKinds];

bool weigh(baldur_idle::Weight *w)
{
    BaldurBatteryWeight b = {};
    if (!&baldur_battery_weigh || !baldur_battery_weigh(4000, &b)) return false;
    *w = {b.uah, b.mv, counter() * 1000 / gHz, b.full}; // the kernel's own time stands still in a sleep
    LOG("battery: %d uAh of %d, %d mV, %d mA taken", b.uah, b.full, b.mv, b.ma);
    return true;
}
const char *sure(const baldur_idle::Weighed &w) { return !w.times || w.sure() ? "" : ", NOT TO BE TRUSTED: begun above full"; }
template <typename Body> void weighed(uint32_t kind, Body body)
{
    baldur_idle::Weight from = {}, to = {};
    if (gWeigh) IOSleep(kSettleMs);
    const bool begun = gWeigh && weigh(&from);
    body();
    if (gWeigh && !(begun && weigh(&to) && gWeighed[kind].add(from, to))) LOG("not weighed: the battery gave no reading");
}
void weighedAll()
{
    static const char *const kName[baldur_idle::kWeighedKinds] = {"awake and dark", "asleep in WFI", "asleep in retention", "the chip's deepest state", "the same with lists"};
    for (uint32_t k = 0; k < baldur_idle::kWeighedKinds; ++k)
        if (const baldur_idle::Weighed &w = gWeighed[k]; w.times)
            LOG("weighed: %s: %d mW (%lld uAh in %llu ms, %u times)%s", kName[k], w.milliwatts(), w.uah, w.ms, w.times, sure(w));
}

void test()
{
    IOSleep(gTest * 1000);
    (void)requests(true);
    if (gWeigh && baldur_platform_usb_online() == 1) LOG("nothing is weighed: a charger is there");
    gWeigh = gWeigh && baldur_platform_usb_online() != 1;
    if (gWeigh && gLevel == 1) {
        for (unsigned n = 0; n < 2; ++n) {
            shade(true);
            IOSleep(3000);
            weighed(baldur_idle::kAwakeDark, [] { IOSleep(gMax * 1000); });
            shade(false);
            IOSleep(gGap * 1000);
        }
    }
    unsigned done = 0;
    for (uint32_t n = 0; n < gCount; ++n) {
        if (n) IOSleep(gGap * 1000);
        LOG("test %u of %u", n + 1, gCount);
        if (gLevel >= 2) {
            done += askMacOS(true);
            continue;
        }
        shade(true);
        IOSleep(3000);                                  // the GPU's vote and the clocks follow the panel
        const baldur_idle::TestSleep step = nextStep();
        if (gDeepWanted && !step.deep && n >= 2 + baldur_idle::kProofs) LOG("not the deepest state: the power chips' clock has not proven itself in the sleeps before");
        int why = 0;
        weighed(baldur_idle::weighedKind(step.retain, step.deep, step.lists), [&] { why = next(step); });
        done += why >= 0;
        shade(false);
    }
    weighedAll();
    LOG("test over: slept %u of %u times", done, gCount);
    flush();
}

// ---- daily use ----

struct {uint32_t sleeps, failed, deep, rests; uint64_t slept; char last[128];} gDaily;       // deep: the chip's own state granted; in the counter's time
constexpr uint32_t kToldInFull = 8, kDailyMost = 24 * 3600;

const char *whyNot()                                    // what a sleep would break; asked once a second, open or closed
{
    static int32_t before;
    const int32_t sent = &native_audio_stats ? native_audio_stats[4] : 0;
    const bool sound = sent != before;                  // a hundred periods a second
    before = sent;
    if (const char *stays = &baldur_platform_stays ? baldur_platform_stays() : nullptr) return stays;
    return baldur_dp_live() ? "a monitor is on" : baldur_usb_used() ? "something uses the USB port" : sound ? "sound plays" : nullptr;
}

// It was opened again, or something began: how the rest went, by the battery's own counter if the charger did not feed it.
void restOver(const baldur_idle::Weight *from, uint32_t sleeps, uint64_t slept, uint64_t began)
{
    baldur_idle::Weight to = {};
    baldur_idle::Weighed w = {};
    const bool weighs = from->ms && weigh(&to) && w.add(*from, to);
    const uint32_t seconds = uint32_t((counter() - began) / gHz);
    snprintf(gDaily.last, sizeof gDaily.last, "the last rest: %u sleeps, %llu of %u s, %d mW%s", gDaily.sleeps - sleeps, (gDaily.slept - slept) / gHz, seconds,
             weighs ? w.milliwatts() : 0, sure(w));
    ++gDaily.rests;
    LOG("%s; the deepest state granted %u times in all", gDaily.last, gDaily.deep);
    flush();
}

void daily()
{
    baldur_idle::Daily rest;
    baldur_idle::Weight from = {};
    uint32_t sleeps = 0;
    uint64_t slept = 0, began = 0;
    const char *told = nullptr;
    bool under = false;                                 // in a rest: between its first sleep and its end
    for (;;) {
        IOSleep(1000);
        const uint32_t after = __atomic_load_n(&gDark, __ATOMIC_ACQUIRE);
        const bool closed = after && baldur_screen_closed();
        const char *busy = whyNot();
        if (closed && busy && busy != told) LOG("closed, but %s: no sleep", busy);
        told = closed ? busy ? busy : told : nullptr;
        const bool due = rest.due(after, closed, busy);
        if (under && !rest.resting()) under = false, restOver(&from, sleeps, slept, began);
        if (!due) continue;
        if (!under) {
            under = true;
            from = {};
            (void)weigh(&from);
            sleeps = gDaily.sleeps, slept = gDaily.slept, began = counter();
        }
        gQuietly = gDaily.sleeps >= kToldInFull;
        const bool alone = gUse == 1 || (gUse == 3 && gDeepWanted && gLineWanted && !proven());
        const uint32_t deep = gDescent.chip;
        const uint64_t at = counter();
        int why = -1;
        if (alone) why = next(nextStep());
        else if (askMacOS(false)) why = kByLimit;
        rest.slept(why == kByLimit);
        if (why < 0) ++gDaily.failed;
        else ++gDaily.sleeps, gDaily.slept += counter() - at, gDaily.deep += gDescent.chip - deep;
    }
}

int sleepsSysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request)
{
    char text[384];
    snprintf(text, sizeof text, "%u sleeps, %llu s, %u did not happen, %u never got down, the deepest state granted %u times, %u proofs; %u rests; %s; macOS's own %u; "
             "the storage's chip slept in %u; the audio DSP %s, crashed in %u", gDaily.sleeps, gDaily.slept / gHz, gDaily.failed, gStayedUp, gDaily.deep, gProofs, gDaily.rests,
             gDaily.rests ? gDaily.last : "none is over yet", gSlept, gChipSlept, &baldur_sensors_dead && baldur_sensors_dead() ? "is DEAD" : "lives", gKilled);
    return SYSCTL_OUT(request, text, strlen(text) + 1);
}
int afterSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *request)
{
    uint32_t wanted;
    int changed;
    const int error = baldur_switch::number(oid, request, gDark, 0, kDailyMost, &wanted, &changed);
    if (!error && changed) __atomic_store_n(&gDark, wanted, __ATOMIC_RELEASE);
    return error;
}
int mostSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *request)
{
    uint32_t wanted;
    int changed;
    const int error = baldur_switch::number(oid, request, gMax, 0, kDailyMost, &wanted, &changed);
    if (!error && changed) __atomic_store_n(&gMax, wanted, __ATOMIC_RELEASE);
    return error;
}
int listsSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *request)
{
    uint32_t wanted;
    int changed;
    const int error = baldur_switch::number(oid, request, gListsWanted, 0, baldur_lists::kStages, &wanted, &changed);
    if (!error && changed) __atomic_store_n(&gListsWanted, wanted, __ATOMIC_RELEASE);
    return error;
}
int storageSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *request)
{
    uint32_t wanted;
    int changed;
    const int error = baldur_switch::number(oid, request, gStoreWanted, 0, 4, &wanted, &changed);
    if (!error && changed) __atomic_store_n(&gStoreWanted, wanted, __ATOMIC_RELEASE);
    return error;
}
int watchdogSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *request)
{
    uint32_t wanted;
    int changed;
    const int error = baldur_switch::number(oid, request, gWatchdogRests, 0, 1, &wanted, &changed);
    if (!error && changed) __atomic_store_n(&gWatchdogRests, wanted, __ATOMIC_RELEASE);
    return error;
}
int votesSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *request)
{
    uint32_t wanted;
    int changed;
    const int error = baldur_switch::number(oid, request, gVotesRest, 0, baldur_kept::kAllGroups, &wanted, &changed);
    if (!error && changed) __atomic_store_n(&gVotesRest, wanted, __ATOMIC_RELEASE);
    return error;
}
int probeSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *request)
{
    uint32_t wanted;
    int changed;
    const int error = baldur_switch::number(oid, request, gProbe.asked, 0, baldur_probe::Points, &wanted, &changed);
    if (!error && changed) gProbe.asked = wanted;
    return error;
}
int trySysctl(struct sysctl_oid *, void *, int, struct sysctl_req *request)
{
    char text[sizeof gTryText];
    strlcpy(text, gTryText, sizeof text);
    if (request->newptr && !baldur_switch::mayTurn()) return EPERM;
    int changed = 0;
    if (const int error = sysctl_io_string(request, text, sizeof text, 0, &changed)) return error;
    static baldur_lists::Tries tries;                   // the sysctl lock: one at a time
    if (!changed) return 0;
    if (const char *wrong = baldur_lists::parse(text, tries)) {
        LOG("the lab's words are not taken: %s", wrong);
        return EINVAL;
    }
    strlcpy(gTryText, text, sizeof gTryText);
    LOG("the lab's words: \"%s\"", gTryText);
    return 0;
}
int radioSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *request)
{
    static bool rests;
    uint32_t wanted;
    int changed;
    const int error = baldur_switch::number(oid, request, rests, 0, 1, &wanted, &changed);
    if (error || !changed || !&baldur_wifi_rest) return error;
    if (gWordsWindow.va) wordsBegin(), words(wanted ? "the lab: the radio goes to rest" : "the lab: the radio comes back");
    rests = radio(wanted);
    if (gRadioLate) gAway.another();
    wordsEnd();
    return 0;
}
int levelSysctl(struct sysctl_oid *oid, void *, int, struct sysctl_req *request)
{
    uint32_t wanted;
    int changed;
    const int error = baldur_switch::number(oid, request, gUse, 1, gLevel, &wanted, &changed);
    if (!error && changed) __atomic_store_n(&gUse, wanted, __ATOMIC_RELEASE);
    return error;
}
struct sysctl_oid gSleepsOid, gAfterOid, gMostOid, gLevelOid, gListsOid, gTryOid, gRadioOid, gStoreOid, gVotesOid, gProbeOid, gWatchdogOid;

void sleepThread(void *, wait_result_t)
{
    if (gLineWanted)
        if (const char *wrong = baldur_wake::open()) gLineWanted = false, LOG("baldur-sleep-line: %s; the looks come often instead", wrong);
    openWords();
    const int answer = baldur_sleep_arm(&kBoard, gLevel >= 2);
    IONotifier *notifier = answer || gLevel < 2 ? nullptr : registerSleepWakeInterest(changed, nullptr, nullptr);
    LOG("level %u: kernel %d (0 is good), %s; limit %u s, %u tests, after %u s of dark (0: never)", gLevel, answer,
        gLevel < 2 ? "macOS is not told" : notifier ? "macOS may sleep" : "no notifications", gMax, gTest ? gCount : 0, gDark);
    if (notifier) hearDates();
    if (!answer && gTest) test();
    if (!answer) {
        baldur_switch::publish(gAfterOid, "baldur_sleep_after", afterSysctl, "seconds after which a tablet closed by its key or a cover sleeps, 0 never",
                               baldur_switch::Who::Screen);
        baldur_switch::publish(gMostOid, "baldur_sleep_most", mostSysctl, "seconds after which a sleep ends by itself, 0 only by the power key",
                               baldur_switch::Who::Screen);
        baldur_switch::publish(gLevelOid, "baldur_sleep_level", levelSysctl, "1 the board alone, 2 macOS sleeps, 3 the same with its cores in retention or deeper",
                               baldur_switch::Who::Screen);
        baldur_switch::publish(gListsOid, "baldur_sleep_lists", listsSysctl, "what the power controller takes away in the deepest sleep: 0 nothing, 1 the same with a witness, 2 sound's bus, 3 pictures' and settings' too, 4 every bus and the crystal, 5 the storage's supplies too",
                               baldur_switch::Who::Screen);
        baldur_switch::publish(gStoreOid, "baldur_sleep_storage", storageSysctl, "the storage while all cores stand still: 0 as always, 1 its link and clocks rest, 2 its power domains too, 3 and its reference clock, 4 and its chip sleeps",
                               baldur_switch::Who::Screen);
        baldur_switch::publish(gVotesOid, "baldur_sleep_votes", votesSysctl, "clock votes the last core takes back in the last stage: 1 the serial blocks', 2 the radio's link's, 4 the graphics block's, 8 the boot program's",
                               baldur_switch::Who::Screen);
        baldur_switch::publish(gWatchdogOid, "baldur_sleep_watchdog", watchdogSysctl, "the hypervisor's watchdog in the chip's deepest state: 0 stays armed and is served, 1 off, as Linux has it",
                               baldur_switch::Who::Screen);
        if (gLab) baldur_switch::publish(gRadioOid, "baldur_sleep_radio", radioSysctl, "the lab: 1 the radio rests as in a sleep, 0 it is back", baldur_switch::Who::Screen);
        if (gLab) baldur_switch::publish(gProbeOid, "baldur_sleep_probe", probeSysctl, "the lab: after the chip's deepest state the tablet RESTARTS as soon as the core 1 is back, 2 looks who woke it, 3 has set the next alarm; 0 never", baldur_switch::Who::Screen);
        if (gLab) baldur_switch::publishText(gTryOid, "baldur_sleep_try", trySysctl, "the lab: NAME:ASLEEP[:AWAKE] ..., requests for the lists, hexadecimal; NAME=... for the last core itself", baldur_switch::Who::Screen);
        baldur_switch::publishText(gSleepsOid, "baldur_sleeps", sleepsSysctl, "how the sleeps of daily use went since the start");
        daily();
    }
    (void)thread_terminate(current_thread());
}

}  // namespace

// For a driver on its way back from a rest: its next step, on record before it is made. Shown only if the machine stops there.
extern "C" void baldur_sleep_words(const char *text) { words(text); }
extern "C" void baldur_sleep_words_end(void) { wordsEnd(); }                        // the radio, later than the sleep waited for it

// For BaldurBattery.cpp: the same list outside a sleep. Reads only.
extern "C" void baldur_requests_tell(const char *why)
{
    LOG("requests, because %s:", why);
    (void)requests(true);
}

extern "C" void baldur_sleep_start(void)
{
    if (!PE_parse_boot_argn("baldur-sleep", &gLevel, sizeof gLevel) || !gLevel) return;
    uint32_t usb = 0;
    if (PE_parse_boot_argn("baldur-sleep-test", &gTest, sizeof gTest) && gTest) gMax = 30;      // nobody is there to press the key
    if (uint32_t most = 0; PE_parse_boot_argn("baldur-sleep-max", &most, sizeof most)) gMax = most < kDailyMost ? most : kDailyMost;
    (void)PE_parse_boot_argn("baldur-sleep-count", &gCount, sizeof gCount);
    (void)PE_parse_boot_argn("baldur-sleep-gap", &gGap, sizeof gGap);
    (void)PE_parse_boot_argn("baldur-sleep-weigh", &gWeigh, sizeof gWeigh);
    uint32_t after = 0;
    if (PE_parse_boot_argn("baldur-sleep-dark", &after, sizeof after)) gDark = after < kDailyMost ? after : kDailyMost;
    (void)PE_parse_boot_argn("baldur-usb", &usb, sizeof usb);
    if (uint32_t deep = 0; PE_parse_boot_argn("baldur-sleep-deep", &deep, sizeof deep) && deep) {
        gDeepWanted = baldur_idle_may_coordinate();
        if (!gDeepWanted) LOG("baldur-sleep-deep: the firmware does not leave the cores' coordination to us (or baldur-cpuidle is off): not that deep");
    }
    if (uint32_t line = 0; PE_parse_boot_argn("baldur-sleep-line", &line, sizeof line)) gLineWanted = line != 0;
    if (uint32_t lab = 0; PE_parse_boot_argn("baldur-sleep-lab", &lab, sizeof lab)) gLab = lab == 1;
    if (uint32_t lists = 0; PE_parse_boot_argn("baldur-sleep-lists", &lists, sizeof lists)) gListsWanted = lists < baldur_lists::kStages ? lists : baldur_lists::kStages;
    if (uint32_t store = 0; PE_parse_boot_argn("baldur-sleep-storage", &store, sizeof store)) gStoreWanted = store < 4 ? store : 4;
    if (uint32_t votes = 0; PE_parse_boot_argn("baldur-sleep-votes", &votes, sizeof votes)) gVotesRest = votes & baldur_kept::kAllGroups;
    if (uint32_t off = 0; PE_parse_boot_argn("baldur-sleep-watchdog", &off, sizeof off)) gWatchdogRests = off == 1;
    if (gTest && !gMax) gMax = 30;
    if (gTest > 3600) gTest = 3600;
    if (gGap > 3600) gGap = 3600;
    gHz = baldur_wake::hertz();
    findKey();
    (void)gCounters.open(0x0c3f0000, 0x400);
    if (gGic.open(kDistributor, 0x10000)) gLines = baldur_idle::lineWords(gGic.rd(0x4));         // GICD_TYPER
    LOG("level %u: power key %s, %u interrupt lines", gLevel, gKey ? "readable" : "NOT readable", gLines * 32);
    counters("now");
    if (!gLines || !gHz) return;
    if (gLevel >= 2 && usb >= 2 && !baldur_usb_sleeps()) {
        // Apple's xHCI driver saves and restores the controller around a sleep, which this controller cannot: it would come back dead.
        LOG("the USB host does not stand a sleep of macOS yet: level 1 instead (baldur-usb=0 for level %u)", gLevel);
        gLevel = 1;
    }
    gUse = gLevel;
    thread_t thread = nullptr;
    if (kernel_thread_start(sleepThread, nullptr, &thread) == KERN_SUCCESS) thread_deallocate(thread);
}

// SPDX-License-Identifier: BSD-2-Clause-Patent
// The driver's own thread (BaldurUsb.cpp, work()) and macOS's sleeps. At every moment of some minutes macOS may go to sleep, and again right after it woke up. Then
// the port is given back within seconds, whoever waits hears of it only after that, and nothing is started until macOS is awake; then the host comes back.
// Each such moment is a process of its own, split off there. sleeps 1: without baldur-usb-rails=2 the supplies stay on.
// Not shown here: the driver's thread between two lines of sleepMessage(), which is why that one notes the sleep before the debt.
#include <cstdarg>
#include <map>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include "sleeps_kernel.h"
#define strlcpy(to, from, size) snprintf(to, size, "%s", from)
#define printf(...) told(__VA_ARGS__)
#define __atomic_load_n(at, order) (moment(), __atomic_load_n(at, order))
#define __atomic_exchange_n(at, value, order) (moment(), __atomic_exchange_n(at, value, order))
#include "BaldurUsb.cpp"
#undef printf
#undef __atomic_load_n
#undef __atomic_exchange_n

unsigned long gPhysBase = 0x80000000, gPhysSize = 0x40000000;
extern "C" bool baldur_more_memory_given(unsigned, uint64_t *, uint64_t *) {return false;}
World world;

namespace {

std::map<uint64_t, uint32_t> registers = {{kTestCore, 0x20}, {kTestCore + 4, 2u << 24}, {kTestCore + 0x18, 0x1000}, {kSwitchPinPa, 0x205}, {kSwitchPinPa + 4, 0}};
std::string lastLines;
uint32_t rails = 2;

bool inside, sleeping, over, owed;                  // in the test's own calls; told to sleep; the port was given back; somebody waits for that
uint64_t actedAt, overAt, moments, wokeAt;
unsigned startsThen, sleeps, tried;
IOPowerStateChangeNotification note = {&note, 0};

[[noreturn]] void fail(const char *what)
{
    fprintf(stderr, "%smoment %llu, %llu ms, sleep %u: FAILED: %s\n", lastLines.c_str(), moments, world.ms, sleeps, what);
    fflush(stderr);
    _exit(1);
}
#define CHECK(x) ((x) ? void() : fail(#x))

bool stopped()
{
    return !world.powered && !world.stream && !world.host && registers[kSwitchPinPa] == 0x205 && !registers[kSwitchPinPa + 4] && world.supplies == (rails < 2) &&
           gController.clocks == (rails < 2) && !baldur_usb_used();
}
void given() {over = true, overAt = world.ms, startsThen = world.starts;}

void sleepNow()
{
    ++sleeps, sleeping = true, over = false, actedAt = world.ms, note.returnValue = 0;
    (void)sleepMessage(nullptr, nullptr, kIOMessageSystemWillSleep, nullptr, &note, sizeof note);
    owed = note.returnValue != 0;
}
// After the first sleep, at every moment. The second one comes `again` ms after the first was over, sooner than this thread can have seen that.
void goOn(uint32_t again)
{
    if (!sleeping) {
        if (sleeps < 2) return world.ms - wokeAt < again ? void() : sleepNow();
        if (world.host) _exit(0);
        return CHECK(world.ms - wokeAt < 2000);
    }
    if (!over) {
        if (owed) return CHECK(world.ms - actedAt < 2000);      // acknowledgeSleepWakeNotification() below sets over
        if (world.ms - actedAt < 2000) return;                  // nobody was there to answer: soon it is stopped all the same
        given();
    }
    CHECK(stopped() && world.starts == startsThen);
    if (world.ms - overAt < 3000) return;
    (void)sleepMessage(nullptr, nullptr, kIOMessageSystemHasPoweredOn, nullptr, nullptr, 0);
    sleeping = false, wokeAt = world.ms;
}

}  // namespace

void moment()
{
    static uint32_t again;
    static int shapeBefore = -1;
    static unsigned near;
    if (inside) return;
    inside = true;
    ++moments;
    if (sleeps) {
        goOn(again);
    } else {
        // Worth a process each: the moments after a change of anything, and now and then one in between.
        const int shape = world.powered | world.stream << 1 | world.host << 2 | world.plugged << 3 | gTending << 4;
        if (shape != shapeBefore) near = 40;
        shapeBefore = shape;
        world.plugged = world.ms > 20000 && world.ms < 30000;
        if (world.ms > 21000 && world.ms < 29000) CHECK(baldur_usb_used());
        if (world.ms > 31000) CHECK(!baldur_usb_used());
        if (near || moments % 101 == 0) {
            near -= near != 0;
            for (const uint32_t pause : {0u, 30u, 400u, 5000u}) {
                fflush(stdout);
                const pid_t child = fork();
                if (!child) {
                    again = pause;
                    sleepNow();
                    break;
                }
                int status = 0;
                if (child < 0 || waitpid(child, &status, 0) != child || status) _exit(1);
                ++tried;
            }
        }
        if (!sleeps && world.ms > 40000) {
            CHECK(world.host && world.starts == 1 && tried > 400);
            printf("sleeps: two sleeps in a row at %u moments, baldur-usb-rails=%u: the port was given back each time\n", tried, rails);
            fflush(stdout);
            _exit(0);
        }
    }
    inside = false;
}
void advance(uint32_t ms)
{
    moment();
    for (const uint64_t end = world.ms + ms; world.ms < end;) {
        ++world.ms;
        if (sleeps && !(world.ms % 10)) moment();
    }
    moment();
}
void told(const char *format, ...)
{
    char line[300];
    va_list a;
    va_start(a, format);
    vsnprintf(line, sizeof line, format, a);
    va_end(a);
    lastLines += line;
    if (lastLines.size() > 2000) lastLines.erase(0, lastLines.find('\n', lastLines.size() - 1500) + 1);
    moment();
}
IOReturn acknowledgeSleepWakeNotification(void *)
{
    if (sleeping && !over) CHECK(stopped()), given();
    return kIOReturnSuccess;
}
bool PE_parse_boot_argn(const char *name, void *value, size_t bytes)
{
    const std::map<std::string, uint32_t> words = {{"baldur-usb", 2}, {"baldur-usb-port", 2}, {"baldur-usb-rails", rails}, {"baldur-sleep", 3}};
    const auto found = words.find(name);
    if (found == words.end()) return false;
    memcpy(value, &found->second, bytes);
    return true;
}

uintptr_t usb_map(uint64_t pa, uint32_t) {return uintptr_t(pa);}
uint32_t ld32(uintptr_t at)
{
    if (at == kTestCore + 0x20 + 0x400) return world.plugged ? 1 : 0;      // the first root port: USB 2
    return registers[at];
}
void st32(uintptr_t at, uint32_t value) {registers[at] = value;}
void usb_pause(uint32_t us) {advance((us + 999) / 1000);}
void usb_flush(void) {moment();}

extern "C" {
bool baldur_usb_hid_rules(void) {return true;}
int baldur_usb_host_enter(void)
{
    CHECK(world.powered && world.stream && world.supplies);
    advance(30);
    return world.host = true, 0;
}
void baldur_usb_host_leave(void) {CHECK(world.powered), advance(20), world.host = false;}
void baldur_usb_host_tend(uint32_t ms) {advance(ms);}
void baldur_usb_host_counts(BaldurUsbCounts *out) {*out = {};}
void baldur_usb_host_report(char *text, size_t size) {snprintf(text, size, "nothing");}
}

int main(int count, char **word)
{
    if (count > 1) rails = uint32_t(atoi(word[1]));
    baldur_usb_start();
    work(nullptr, 0);
    fail("the thread came back");
}

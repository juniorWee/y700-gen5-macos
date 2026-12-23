// The real BaldurPowerOff.cpp: the stages XNU goes through, with and without something that hangs.
#include "hostkit.h"
#include "BaldurPlatform.h"
#include <string>
static int gInShutdown, gWill, gUserspace, gFlashDead, gPanic, gRefuse; static unsigned gFlushes, gLogs, gUnserved, gPrevious; static int gRebooted = -1; static std::string gEnd;
static double seconds() { return double(mach_absolute_time() - 1000000000ull) / 1e9; }
typedef IOReturn (*Handler)(void *, void *, UInt32, IOService *, void *, unsigned long); static Handler gHandler;
IONotifier *registerPrioritySleepWakeInterest(Handler h, void *, void *) { gHandler = h; return (IONotifier *)&gHandler; }
static int previous(unsigned type) { ++gPrevious; printf("%30s BootReset: %u\n", "", type); return -1; }
extern "C" {
int (*PE_halt_restart)(unsigned int type) = previous;
unsigned panic_active(void) { return gPanic; }
int get_system_inshutdown(void) { return gInShutdown; }
int get_system_inuserspacereboot(void) { return gUserspace; }
int IOPMRootDomainGetWillShutdown(void) { return gWill; }
int reboot_kernel(int howto, char *) { gRebooted = howto; gInShutdown = 1; gHandler(nullptr, nullptr, 0x255, nullptr, nullptr, 0); return 0; }
int native_ufs_store_sync(void) { if (gFlashDead) IOSleep(100000000); IOSleep(40); ++gFlushes; return 1; }
void boot_log_flush_now(void) { ++gLogs; }
void boot_reset_watchdog_stop(void) { ++gUnserved; }
}
int32_t host_psci(uint32_t f) { printf("%10.3f PSCI %#x after %u flushes\n", seconds(), f, gFlushes); gEnd += f == 0x84000008 ? "off " : f == 0x84000009 ? "reset " : "?"; if (gRefuse) return -1; printf("OK, ended with %s\n", gEnd.c_str()); fflush(stdout); throw gEnd; }
#define EXPECT(e) CHECK(gEnd == e)
static std::string run(const std::string &what)
{
    host_boot_arg("dummy", 0);
    if (what == "nowait") host_boot_arg("baldur-poweroff-wait", 0);
    IOService::getPlatform()->busy = what == "busy" ? 3 : 0;
    baldur_platform_poweroff(what == "level1" ? 1 : 2);
    CHECK((PE_halt_restart != previous) == (what != "level1"));
    IOSleep(100000);
    if (what == "busy") { CHECK(host_count("devices still starting: 3") == 1); return "busy"; }
    // What XNU calls in a panic (debug.c): begin, sync, the restart. With panic-hold=1 BootReset.c already keeps the first one.
    if (what == "panic") { gPanic = 1; for (unsigned type : {kPEPanicBegin, kPEPanicSync, kPEPanicRestartCPU, kPERestartCPU, kPEHaltCPU}) PE_halt_restart(type); CHECK(gPrevious == 5 && gEnd.empty() && !gFlushes && !gLogs); return "passed on"; }
    if (what == "hang") { CHECK(PE_halt_restart(2) == -1 && gPrevious == 1); return "passed on"; }
    if (what == "userspace") { gUserspace = gWill = 1; IOSleep(600000); CHECK(gRebooted == -1 && gEnd.empty()); return "left alone"; }
    gWill = 1;
    if (what == "processes") { IOSleep(400000); }                             // launchd never gets there
    IOSleep(12000); gInShutdown = 1;
    gHandler(nullptr, nullptr, 0x255, nullptr, nullptr, 0);
    if (what == "files" || what == "deadflash" || what == "nowait") { if (what == "deadflash") gFlashDead = 1; IOSleep(300000); if (what == "nowait") { CHECK(gEnd.empty()); return "waited"; } }
    IOSleep(4000);
    const bool off = what == "off" || what == "devices" || what == "refused";
    gHandler(nullptr, nullptr, off ? 0x250 : 0x310, nullptr, nullptr, 0);
    if (what == "devices") IOSleep(100000);
    if (what == "paniclate") { gPanic = 1; PE_halt_restart(kPEPanicBegin); PE_halt_restart(kPEPanicRestartCPU); CHECK(gPrevious == 2 && gEnd.empty() && !gFlushes); return "passed on"; }
    IOSleep(500);
    if (what == "refused") gRefuse = 1;
    PE_halt_restart(off ? 0 : 1);
    if (what == "level1") { CHECK(gPrevious == 1 && !gFlushes && gEnd.empty()); return "watched"; }
    if (what == "refused") { EXPECT("off reset "); CHECK(gUnserved == 1); return "refused"; }
    return "nothing happened";
}
#include <exception>
static std::string gWhat;
int main(int argc, char **argv)
{
    gWhat = argc > 1 ? argv[1] : "restart"; host_begin("main");
    // An SMC does not return: the thread that made it ends the program with what the firmware was asked for.
    std::set_terminate([] {
        try { std::rethrow_exception(std::current_exception()); }
        catch (std::string &end) {
            const bool off = gWhat == "off" || gWhat == "devices";
            const std::string want = off ? "off " : "reset ";
            if (end != want) { printf("FAILED: %s, wanted %s\n", end.c_str(), want.c_str()); _exit(1); }
            if (gWhat != "deadflash" && !(gFlushes && gLogs)) { printf("FAILED: not flushed\n"); _exit(1); }
            if (gWhat == "processes" && gRebooted != 0) { printf("FAILED: no reboot_kernel\n"); _exit(1); }
            printf("OK %s at %.1f s\n", gWhat.c_str(), seconds()); fflush(stdout); _exit(0);
        } catch (...) {}
        _exit(1);
    });
    const std::string r = run(gWhat);
    printf("OK %s: %s\n", gWhat.c_str(), r.c_str());
    fflush(stdout); _exit(0);
}

// BaldurSd is not here: no card.
extern "C" bool baldur_sd_shutdown(void) { return true; }

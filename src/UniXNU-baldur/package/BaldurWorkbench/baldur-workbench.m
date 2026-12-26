// SPDX-License-Identifier: BSD-2-Clause-Patent
// A benchmark for work, with nothing but what macOS brings: what a program like Photoshop or DaVinci Resolve asks of the graphics driver, how long it
// takes, and whether the result is right. The known faults make no noise: kernels with SIMD groups that calculate wrongly, and a GPU that is started
// again after a dispatch of more than half a second. So every result is compared with the same work on the processors. No window; docs/performance.md.
//   baldur-workbench                 every test once, one line each
//   baldur-workbench --quick         the same with less work, under 20 s
//   baldur-workbench --steady MIN    every test once, then again and again for MIN minutes with one line a minute
//   --only NAME[,NAME]  --skip NAME[,NAME]  --kernel-log FILE (the newest lines of the kernel's log, which lab.sh keeps there)
// Exit code 0: everything right; 1: something wrong; 2: used wrongly.
//
// The tests run in a process of their own (--worker). One that hangs or is ended by the graphics driver costs that test, and the rest goes on in a new
// process. A kernel of 3 or 8 s that failed is not tried again: the driver gives the GPU up after 32 restarts, and the desktop with it.
#import "Work.h"
#import <IOKit/IOKitLib.h>
#import <mach-o/dyld.h>
#import <poll.h>
#import <signal.h>
#import <spawn.h>
#import <sys/sysctl.h>
#import <sys/wait.h>

extern char **environ;

typedef struct {
    const char *name;
    WorkResult (*run)(Work *);
    unsigned limit;             // seconds, the first time (with the processors' part); ended after that
    bool alone;                 // a long dispatch: once wrong, not again
} Test;
static const Test kTests[] = {
    {"coreimage", workCoreImage, 150, false}, {"mps", workConvolution, 60, false}, {"lanes", workLanes, 60, false}, {"faces", workFaces, 90, false},
    {"film", workFilm, 120, false},           {"slices", workSlices, 60, false},   {"kernel3", workThree, 60, true}, {"kernel8", workEight, 80, true},
};
enum { kCount = sizeof kTests / sizeof *kTests, kPatience = 3 };     // so often may a test end its process before it is left out
static const double kHottest = 45;      // C: the steady load ends when the battery gets there, the limit of docs/performance.md

static int indexOf(const char *name)
{
    for (int i = 0; i < kCount; ++i)
        if (!strcmp(kTests[i].name, name)) return i;
    return -1;
}

static bool names(const char *list, unsigned *mask)       // "a,b" as bits
{
    char text[200];
    if (!list || strlcpy(text, list, sizeof text) >= sizeof text) return false;
    *mask = 0;
    for (char *rest = text, *name; (name = strsep(&rest, ","));) {
        const int at = indexOf(name);
        if (at < 0) return false;
        *mask |= 1u << at;
    }
    return true;
}

// ---- what user space can read -------------------------------------------------------------------------------------------------------------
// The battery's temperature and the watts the machine takes, from AppleSmartBattery (package/BaldurPlatform). The rest is in the kernel's log.

typedef struct { double watts, battery; } Power;      // NAN: not known

static Power power(void)
{
    Power p = {NAN, NAN};
    io_service_t s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("AppleSmartBattery"));
    if (!s) return p;
    NSNumber *t = CFBridgingRelease(IORegistryEntryCreateCFProperty(s, CFSTR("Temperature"), NULL, 0));
    NSDictionary *d = CFBridgingRelease(IORegistryEntryCreateCFProperty(s, CFSTR("PowerTelemetryData"), NULL, 0));
    IOObjectRelease(s);
    if ([t isKindOfClass:NSNumber.class] && t.intValue) p.battery = t.intValue / 100.0;
    NSNumber *load = [d isKindOfClass:NSDictionary.class] ? d[@"SystemLoad"] : nil;
    if ([load isKindOfClass:NSNumber.class] && load.intValue > 0) p.watts = load.intValue / 1000.0;
    return p;
}

static NSString *beside(Power p)
{
    NSString *watts = isnan(p.watts) ? @"- W" : [NSString stringWithFormat:@"%.1f W", p.watts];
    return [watts stringByAppendingString:isnan(p.battery) ? @", battery - C" : [NSString stringWithFormat:@", battery %.1f C", p.battery]];
}

static NSString *kernelText(NSString *file)
{
    NSData *data = file ? [NSData dataWithContentsOfFile:file] : nil;
    return data ? [[NSString alloc] initWithData:data encoding:NSISOLatin1StringEncoding] : nil;
}

static NSString *kernelSays(NSString *text, NSString *before)      // before: what stood there when the test began
{
    if (!text) return @"";
    const WorkKernel k = work_kernel(text.UTF8String);
    NSMutableString *all = [NSMutableString stringWithString:@" | log: "];
    if (k.live) [all appendFormat:@"GPU %u MHz (%u on average) %.1f C, CPU %.1f C%@", k.mhz, k.average, k.gpu, k.cpu, [text isEqualToString:before ?: @""] ? @", from before this test" : @""];
    else [all appendString:@"no GPU line yet"];
    if (k.hangs) [all appendFormat:@", GPU hangs so far %u", k.hangs];
    if (k.given_up) [all appendString:@", GPU GIVEN UP"];
    return all;
}

// ---- the process that works ---------------------------------------------------------------------------------------------------------------

typedef struct {
    bool quick;
    unsigned skip;              // tests left out
    int from;                   // the first round starts here
    unsigned round;
    double start, until;        // workNow() of the first process; until 0: one round
    const char *log;
} Job;

typedef struct { unsigned times, wrong; double ms; } Tally;

static void minuteLine(const Job *job, unsigned minute, const Tally *t, unsigned chains, double wattsSum, unsigned wattsCount, double rate, double firstRate)
{
    NSMutableString *line = [NSMutableString stringWithFormat:@"minute %2u: %u rounds |", minute, chains];
    unsigned wrong = 0;
    for (int i = 0; i < kCount; ++i) {
        if (t[i].times) [line appendFormat:@" %s %.0f ms", kTests[i].name, t[i].ms / t[i].times];
        else [line appendFormat:@" %s -", kTests[i].name];
        wrong += t[i].wrong;
    }
    [line appendFormat:@" | wrong %u | ", wrong];
    if (rate > 0 && firstRate > 0) [line appendFormat:@"GPU speed %.0f %% of the first round's | ", rate / firstRate * 100];
    Power p = power();
    if (wattsCount) p.watts = wattsSum / wattsCount;
    [line appendFormat:@"%@%@", beside(p), kernelSays(kernelText(job->log ? @(job->log) : nil), nil)];
    printf("%s\n", line.UTF8String);
    fflush(stdout);
}

static int work(const Job *job)
{
    Work *w = [Work new];
    w.quick = job->quick;
    w.device = MTLCreateSystemDefaultDevice();
    w.queue = [w.device newCommandQueue];
    if (!w.queue) {
        printf("@gone\nno GPU with Metal here\n");
        return 4;
    }
    NSString *log = job->log ? @(job->log) : nil;
    Tally tally[kCount] = {{0}};
    unsigned chains = 0, wattsCount = 0, minute = (unsigned)((workNow() - job->start) / 60e3);
    double wattsSum = 0, rateSum = 0, firstRate = 0;
    unsigned rateCount = 0, told[kCount] = {0};
    if (job->until && getenv("BALDUR_WORK_RATE")) firstRate = atof(getenv("BALDUR_WORK_RATE"));
    for (unsigned round = job->round;; ++round) {
        for (int i = round == job->round ? job->from : 0; i < kCount; ++i) @autoreleasepool {
            if (job->skip >> i & 1) continue;
            if (job->until && workNow() >= job->until) return 0;
            if (getppid() == 1) return 0;                   // whoever watched is gone
            printf("@begin %d %u %u\n", i, round, kTests[i].limit);
            fflush(stdout);
            NSString *before = kernelText(log);
            if (WORK_SPOIL("crash") && kTests[i].run == workLanes) abort();
            if (WORK_SPOIL("hang") && kTests[i].run == workLanes) pause();
            const WorkResult r = kTests[i].run(w);
            Power p = power();
            if (WORK_SPOIL("heat")) p.battery = 44 + round;
            ++tally[i].times, tally[i].ms += r.ms, tally[i].wrong += !r.right;
            if (!isnan(p.watts)) wattsSum += p.watts, ++wattsCount;
            if (kTests[i].run == workSlices && r.right) {
                rateSum += r.rate, ++rateCount;
                if (firstRate <= 0) firstRate = r.rate, printf("@rate %.3f\n", firstRate);
            }
            if (round == 1 || (!r.right && ++told[i] <= 3)) {               // a fault that is there every time need not be told every time
                NSMutableString *line = [NSMutableString stringWithFormat:@"%-9s %8.0f ms  %s  %s", kTests[i].name, r.ms, r.right ? "right" : "WRONG", r.text];
                if (r.gpu > 0) [line appendFormat:@"; GPU %.0f ms", r.gpu];
                if (r.rate > 0) [line appendFormat:@", %.0f million steps/s", r.rate];
                [line appendFormat:@" | %@%@", beside(p), kernelSays(kernelText(log), before)];
                if (round > 1) [line insertString:[NSString stringWithFormat:@"  round %u: ", round] atIndex:0];
                printf("%s\n", line.UTF8String);
            }
            printf("@end %d %d %d\n", i, r.right, r.lost);
            fflush(stdout);
            if (r.lost) return 3;                            // a new process for the rest
            if (job->until && p.battery >= kHottest) {
                printf("the battery is at %.1f C: ended here\n", p.battery), fflush(stdout);
                return 0;
            }
            const unsigned now = (unsigned)((workNow() - job->start) / 60e3);
            if (job->until && now > minute) {
                minuteLine(job, now, tally, chains, wattsSum, wattsCount, rateCount ? rateSum / rateCount : 0, firstRate);
                minute = now, chains = 0, wattsSum = rateSum = 0, wattsCount = rateCount = 0;
                memset(tally, 0, sizeof tally);
            }
        }
        ++chains;
        if (!job->until) return 0;
        if (round == 1) printf("the same again until minute %.0f; a line a minute with the average of each test, another one the first three times something is wrong\n", (job->until - job->start) / 60e3), fflush(stdout);
    }
}

// ---- the process that watches --------------------------------------------------------------------------------------------------------------

typedef struct { int pid, from; char text[8192]; size_t used; } Child;

static bool startChild(Child *c, const Job *job, double rate)
{
    char path[1024], numbers[6][40];
    uint32_t size = sizeof path;
    int ends[2];
    if (_NSGetExecutablePath(path, &size) || pipe(ends)) return false;
    snprintf(numbers[0], 40, "%u", job->skip), snprintf(numbers[1], 40, "%d", job->from), snprintf(numbers[2], 40, "%u", job->round);
    snprintf(numbers[3], 40, "%.0f", job->start), snprintf(numbers[4], 40, "%.0f", job->until);
    char *args[] = {path, (char *)"--worker", (char *)(job->quick ? "1" : "0"), numbers[0], numbers[1], numbers[2], numbers[3], numbers[4], (char *)job->log, NULL};
    snprintf(numbers[5], 40, "%.3f", rate);
    setenv("BALDUR_WORK_RATE", numbers[5], 1);
    posix_spawn_file_actions_t files;
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_adddup2(&files, ends[1], STDOUT_FILENO);
    posix_spawn_file_actions_addclose(&files, ends[0]);
    posix_spawn_file_actions_addclose(&files, ends[1]);
    const int error = posix_spawn(&c->pid, path, &files, NULL, args, environ);
    posix_spawn_file_actions_destroy(&files);
    close(ends[1]);
    c->from = ends[0], c->used = 0;
    if (error) close(ends[0]);
    return !error;
}

static int endChild(Child *c, bool now)      // its status; -1: it cannot be ended (stuck in the kernel)
{
    int status = -1;
    if (now) kill(c->pid, SIGKILL);
    for (int i = 0; i < 100; ++i, usleep(100000))
        if (waitpid(c->pid, &status, WNOHANG) == c->pid) return status;
    if (!now) return endChild(c, true);
    return -1;
}

static int watch(Job job)
{
    unsigned bad = 0, ran = 0, silent = 0, died[kCount] = {0};
    double rate = 0;
    for (;;) {
        Child c;
        if (!startChild(&c, &job, rate)) {
            printf("the working process does not start: %s\n", strerror(errno));
            return 1;
        }
        int at = -1, gone = 0;
        bool ended = false, inTest = false, lost = false;
        double limit = workNow() + 60e3;
        while (!ended && !gone) {
            struct pollfd p = {c.from, POLLIN, 0};
            const double left = limit - workNow();
            if (left <= 0) {
                gone = 2;
                break;
            }
            if (poll(&p, 1, (int)MIN(left + 1, 1000)) <= 0) continue;
            const ssize_t n = read(c.from, c.text + c.used, sizeof c.text - 1 - c.used);
            if (n <= 0) {
                ended = true;
                break;
            }
            c.used += (size_t)n;
            c.text[c.used] = 0;
            char *line = c.text;
            for (char *end; (end = strchr(line, '\n')); line = end + 1) {
                *end = 0;
                int one = 0, right = 0, gave = 0;
                unsigned round = 0, seconds = 0;
                if (sscanf(line, "@begin %d %u %u", &one, &round, &seconds) == 3 && one >= 0 && one < kCount) {
                    at = one, job.round = round, inTest = true, limit = workNow() + (WORK_SPOIL("hang") ? 2 : seconds) * 1e3;
                } else if (sscanf(line, "@end %d %d %d", &one, &right, &gave) == 3 && one >= 0 && one < kCount) {
                    inTest = false, lost = gave, limit = workNow() + 60e3;
                    ran |= 1u << one;
                    if (!right) {
                        bad |= 1u << one;
                        if (kTests[one].alone) job.skip |= 1u << one;
                    }
                } else if (sscanf(line, "@rate %lf", &rate) == 1 || line[0] == '@') {
                } else {
                    puts(line);
                }
            }
            fflush(stdout);
            c.used = strlen(line);
            memmove(c.text, line, c.used + 1);
            if (c.used >= sizeof c.text - 1) c.used = 0;
        }
        const int status = endChild(&c, gone != 0);
        close(c.from);
        for (int i = 1; i <= 2; ++i)                                   // the films of WorkFilm.m, if it could not remove them itself
            [NSFileManager.defaultManager removeItemAtPath:[NSTemporaryDirectory() stringByAppendingFormat:@"baldur-workbench-%d-%d.mov", c.pid, i] error:NULL];
        if (at < 0) {
            if (!status) break;                                        // nothing was left to do
            printf("the working process ended before its first test (status 0x%x)\n", status);
            if (++silent >= kPatience || !ran) return 1;
            continue;
        }
        if (!inTest && !lost && status == 0) break;                    // all done
        if (inTest) {                                                  // it ended, or was ended, in the middle of a test
            ran |= 1u << at, bad |= 1u << at;
            if (kTests[at].alone) job.skip |= 1u << at;
            if (gone) printf("%-9s        - ms  WRONG  no end within %u s, the process was %s\n", kTests[at].name, kTests[at].limit, status == -1 ? "left behind: it cannot be ended" : "ended");
            else if (WIFSIGNALED(status)) printf("%-9s        - ms  WRONG  the process was ended by signal %d (%s)\n", kTests[at].name, WTERMSIG(status), strsignal(WTERMSIG(status)));
            else printf("%-9s        - ms  WRONG  the process ended with code %d\n", kTests[at].name, WEXITSTATUS(status));
        } else if (!lost) {                                            // between two tests
            printf("the working process ended after %s (status 0x%x)\n", kTests[at].name, status);
        }
        if (++died[at] >= kPatience && !(job.skip >> at & 1)) {
            job.skip |= 1u << at;
            printf("%-9s left out from now on, it failed %u times\n", kTests[at].name, died[at]);
        } else if (job.until && kTests[at].alone && (job.skip >> at & 1)) {
            printf("%-9s left out from now on: every failure may be a restart of the GPU, and 32 of them end the desktop\n", kTests[at].name);
        }
        fflush(stdout);
        if (job.skip == (1u << kCount) - 1) break;
        job.from = at + 1;                                             // the same round, behind the test that failed
        if (!job.until && job.from >= kCount) break;
        if (job.from >= kCount) job.from = 0, ++job.round;
        if (job.until && workNow() >= job.until) break;
    }
    unsigned good = ran & ~bad;
    printf("verdict: %d of %d tests right", __builtin_popcount(good), __builtin_popcount(ran));
    for (int i = 0, first = 1; i < kCount; ++i)
        if (bad >> i & 1) printf("%s %s", first ? "; WRONG:" : ",", kTests[i].name), first = 0;
    printf("\n");
    return bad ? 1 : 0;
}

static int usage(void)
{
    fprintf(stderr, "usage: baldur-workbench [--quick] [--steady MINUTES] [--only NAME,...] [--skip NAME,...] [--kernel-log FILE]\ntests:");
    for (int i = 0; i < kCount; ++i) fprintf(stderr, " %s", kTests[i].name);
    fprintf(stderr, "\n");
    return 2;
}

int main(int argc, char **argv)
{
    @autoreleasepool {
        Job job = {.round = 1, .start = workNow()};
        if (argc >= 8 && !strcmp(argv[1], "--worker")) {
            job = (Job){.quick = argv[2][0] == '1', .skip = (unsigned)atoi(argv[3]), .from = atoi(argv[4]), .round = (unsigned)atoi(argv[5]), .start = atof(argv[6]), .until = atof(argv[7]),
                        .log = argc > 8 ? argv[8] : NULL};
            return work(&job);
        }
        double minutes = 0;
        for (int i = 1; i < argc; ++i) {
            const char *word = argv[i], *value = i + 1 < argc ? argv[i + 1] : NULL;
            unsigned mask = 0;
            if (!strcmp(word, "--quick")) job.quick = true;
            else if (!strcmp(word, "--steady") && value && (minutes = atof(value)) > 0 && minutes <= 1440) ++i;
            else if (!strcmp(word, "--only") && names(value, &mask)) job.skip |= ~mask & ((1u << kCount) - 1), ++i;
            else if (!strcmp(word, "--skip") && names(value, &mask)) job.skip |= mask, ++i;
            else if (!strcmp(word, "--kernel-log") && value) job.log = value, ++i;
            else return usage();
        }
        if (minutes > 0) job.until = job.start + minutes * 60e3;
        char model[80] = "?", build[40] = "?";
        size_t size = sizeof model;
        sysctlbyname("hw.model", model, &size, NULL, 0);
        size = sizeof build;
        sysctlbyname("kern.osversion", build, &size, NULL, 0);
        const time_t now = time(NULL);
        char when[40];
        strftime(when, sizeof when, "%F %T", localtime(&now));
        printf("baldur-workbench%s, %s, %s, macOS %s, %d processors, %s\n", job.quick ? " --quick" : "", when, model, build, (int)NSProcessInfo.processInfo.activeProcessorCount, beside(power()).UTF8String);
        if (!job.log) printf("GPU clock and the temperatures of GPU and CPU: only the kernel's log has them ([iceland-gpu] live, every 30 s of work)\n");
        fflush(stdout);
        return watch(job);
    }
}

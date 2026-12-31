// SPDX-License-Identifier: BSD-2-Clause-Patent
// Which windows are on the screen, and which programs used the processors meanwhile. Neither needs a permission: window titles are not asked for.
#pragma once
#import <AppKit/AppKit.h>
#include <stdio.h>
#include <string.h>
#include "Aim.h"

// The largest window in front of the program with that identifier (nil: this one). By its process, because the owner's name in the list is the
// localized one (Safari浏览器): rounds before 28 December found no window of Safari or System Settings on a Chinese system.
static CGRect largestWindow(NSString *identifier, CGWindowID *number)
{
    NSMutableSet *owners = [NSMutableSet set];
    if (!identifier) [owners addObject:@(getpid())];
    else for (NSRunningApplication *app in [NSRunningApplication runningApplicationsWithBundleIdentifier:identifier]) [owners addObject:@(app.processIdentifier)];
    CGRect best = CGRectZero;
    for (NSDictionary *w in CFBridgingRelease(CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID))) {
        CGRect at;
        if (![owners containsObject:w[(id)kCGWindowOwnerPID]] || [w[(id)kCGWindowLayer] intValue] ||
            !CGRectMakeWithDictionaryRepresentation((CFDictionaryRef)w[(id)kCGWindowBounds], &at)) continue;
        if (at.size.width * at.size.height <= best.size.width * best.size.height) continue;
        best = at;
        if (number) *number = [w[(id)kCGWindowNumber] unsignedIntValue];
    }
    return best;
}

// Where across that window a finger can move from top to bottom without touching an ordinary window in front of it. The list comes from front to back.
static bool freeColumn(CGWindowID number, CGRect at, double top, double bottom, double *across)
{
    AimBox front[64];
    unsigned count = 0;
    for (NSDictionary *w in CFBridgingRelease(CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly | kCGWindowListExcludeDesktopElements, kCGNullWindowID))) {
        CGRect r;
        if ([w[(id)kCGWindowNumber] unsignedIntValue] == number) break;
        if (count == 64 || [w[(id)kCGWindowLayer] intValue] || !CGRectMakeWithDictionaryRepresentation((CFDictionaryRef)w[(id)kCGWindowBounds], &r)) continue;
        front[count++] = (AimBox){r.origin.x, r.origin.y, r.size.width, r.size.height};
    }
    return aim_column((AimBox){at.origin.x, at.origin.y, at.size.width, at.size.height}, top, bottom, front, count, across);
}

// Where that window is now.
static CGRect frameOf(CGWindowID number)
{
    const void *one[] = {(const void *)(uintptr_t)number};
    CFArrayRef list = CFArrayCreate(NULL, one, 1, NULL);
    NSDictionary *w = [(NSArray *)CFBridgingRelease(CGWindowListCreateDescriptionFromArray(list)) firstObject];
    CFRelease(list);
    CGRect at = CGRectZero;
    if (w) CGRectMakeWithDictionaryRepresentation((CFDictionaryRef)w[(id)kCGWindowBounds], &at);
    return at;
}

static NSSet *windowNumbers(void)
{
    NSMutableSet *all = [NSMutableSet set];
    for (NSDictionary *w in CFBridgingRelease(CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID))) [all addObject:w[(id)kCGWindowNumber]];
    return all;
}
// The windows that were not there before; how many. The process id is for the lab, which starts that program anew.
static unsigned newWindows(NSSet *before)
{
    unsigned n = 0;
    for (NSDictionary *w in CFBridgingRelease(CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID))) {
        CGRect at;
        if ([before containsObject:w[(id)kCGWindowNumber]] || !CGRectMakeWithDictionaryRepresentation((CFDictionaryRef)w[(id)kCGWindowBounds], &at)) continue;
        if (++n <= 6) printf("    came: %s, %.0fx%.0f points, layer %d (pid %d)\n", [w[(id)kCGWindowOwnerName] UTF8String] ?: "?", at.size.width, at.size.height,
                             [w[(id)kCGWindowLayer] intValue], [w[(id)kCGWindowOwnerPID] intValue]);
    }
    return n;
}

// The processor time of every program so far, from ps, which may see those of other users. Its hundredths of a second are enough for spans of seconds.
enum {SharesMost = 2048};
typedef struct {int pid; double seconds; char name[40];} Share;
typedef struct {Share at[SharesMost]; unsigned count; double when;} Shares;

static bool share_parse(Share *s, const char *line)
{
    long minutes = 0;
    int from = 0;
    double seconds = 0;
    if (sscanf(line, "%d %ld:%lf %n", &s->pid, &minutes, &seconds, &from) != 3 || !from || !line[from]) return false;
    const char *slash = strrchr(line + from, '/');
    snprintf(s->name, sizeof s->name, "%s", slash ? slash + 1 : line + from);
    s->name[strcspn(s->name, "\n")] = 0;
    s->seconds = minutes * 60 + seconds;
    return true;
}
static void shares_read(Shares *all)
{
    char line[2048];
    all->count = 0;
    all->when = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
    FILE *ps = popen("/bin/ps -axo pid=,time=,comm=", "r");
    if (!ps) return;
    while (fgets(line, sizeof line, ps)) all->count += all->count < SharesMost && share_parse(&all->at[all->count], line);
    pclose(ps);
}
static void shares_tell(const Shares *before, const Shares *after)
{
    static Share used[SharesMost];
    unsigned n = 0, shown = 0;
    for (unsigned i = 0; i < after->count; ++i) {
        Share s = after->at[i];
        for (unsigned j = 0; j < before->count; ++j)
            if (before->at[j].pid == s.pid) { s.seconds -= before->at[j].seconds; break; }
        used[n++] = s;
    }
    const double span = after->when - before->when;
    printf("    processors, %.1f s:", span);
    while (span > 0 && shown < 8) {
        unsigned most = n;
        for (unsigned i = 0; i < n; ++i) if (used[i].seconds / span >= 0.02 && (most == n || used[i].seconds > used[most].seconds)) most = i;
        if (most == n) break;
        printf("%s %s %.0f %%", shown++ ? "," : "", used[most].name, 100 * used[most].seconds / span);
        used[most].seconds = 0;
    }
    puts(shown ? "" : " nothing above 2 %");
}

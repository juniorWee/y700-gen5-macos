// SPDX-License-Identifier: BSD-2-Clause-Patent
// Exercise the actual menu item using isolated, controlled sysctl responses.
// No NSStatusItem is created. No application preferences are touched.
#import <AppKit/AppKit.h>
#include <sys/sysctl.h>
#include <assert.h>
#include <errno.h>
static int mode, value, writes, lastError, keeps;
static int fakeSysctl(const char *key, void *out, size_t *len, void *in, size_t size) {
    assert(!strcmp(key,"debug.baldur_gpu_budget"));
    if (mode == 1) { errno = ENOENT; return -1; }
    if (in) {
        assert(size == sizeof(int));
        ++writes;
        if (mode == 2) { errno = EPERM; return -1; }
        if (mode != 3) value=*(int *)in;
    } else {
        if (mode == 4) { *len = 0; return 0; }
        assert(out && len && *len == sizeof(int));
        *(int *)out=value;
    }
    return 0;
}
#define main menuMain
#define sysctlbyname fakeSysctl
#include "BaldurMenu.m"
#undef main
#undef sysctlbyname
@interface TestMenu : BaldurMenu
@end
@implementation TestMenu
- (void)keep { ++keeps; }
- (void)gpuBudgetError:(int)error { lastError = error ? error : EIO; }
@end
int main(void) {
    @autoreleasepool {
        TestMenu *object=[TestMenu new];
        NSMenu *menu=[NSMenu new];
        NSMenuItem *item=[menu addItemWithTitle:@"Budget" action:@selector(toggleGpuBudget:) keyEquivalent:@""];
        item.target=object;
        object.gpuBudget=item;
        mode=1;
        assert([object readGpuBudget]==-1 && item.hidden && !writes);
        mode=4;
        assert([object readGpuBudget]==-1 && item.hidden && !writes);
        mode=0;
        value=2;
        assert([object readGpuBudget]==-1 && item.hidden && !writes);
        value=0;
        assert([object readGpuBudget]==0 && !item.hidden && item.state==0 && !writes);
        [object toggleGpuBudget:item];
        assert(value==1 && keeps==1 && writes==1 && item.state==1);
        value=0;
        [object toggleGpuBudget:item];
        assert(value==1 && item.state==1 && keeps==2 && writes==2);
        mode=2;
        [object toggleGpuBudget:item];
        assert(lastError==EPERM && item.state==1 && writes==3 && keeps==2);
        mode=3;
        [object toggleGpuBudget:item];
        assert(lastError==EIO && item.state==1 && writes==4 && keeps==2);
        mode=0;
        [object toggleGpuBudget:item];
        assert(!value && !item.state && writes==5 && keeps==3);
        mode=1;
        [object toggleGpuBudget:item];
        assert(item.hidden && writes==5 && lastError==ENXIO);
        puts("PASS NSMenuItem: hidden on ENOENT, no startup write, off/on, external change, denied, mismatch, on/off, removed");
    }
}

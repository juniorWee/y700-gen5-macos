// The kernel's part of an OpenGL window, for the rig: selectors 20 to 22 of open type 0 as in UniXNU's NativeAdrenoPublish.cpp
// (handleGlSurfaceMethod), one task only. The window's number and size come from the calls SkyLight makes in the same process.
#include <IOKit/IOKitLib.h>
#include <IOSurface/IOSurfaceRef.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
extern "C" {
kern_return_t IOAccelCreateSurface(io_service_t, uint32_t, uint32_t, void *);
kern_return_t IOAccelSetSurfaceFramebufferShape(void *, const void *, uint32_t, uint32_t);
}
namespace {
struct Entry {uint32_t sid, width, height, flags; bool registered; uint64_t generation, mode; void *connection;} table[16];
uint64_t nextGeneration = 1;
pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
Entry *find(uint32_t sid, bool create)
{
    Entry *free = nullptr;
    for (Entry &e : table) {
        if (e.sid == sid) return &e;
        if (!e.sid && !free) free = &e;
    }
    if (!create || !free) return nullptr;
    *free = {};
    free->sid = sid;
    return free;
}
kern_return_t created(io_service_t service, uint32_t sid, uint32_t mode, void *connect)
{
    const kern_return_t r = IOAccelCreateSurface(service, sid, mode, connect);
    pthread_mutex_lock(&lock);
    if (Entry *e = r ? nullptr : find(sid, true)) e->flags = mode, e->connection = *(void **)connect;
    pthread_mutex_unlock(&lock);
    fprintf(stderr, "rig: window surface %#x, mode %#x, type %#x -> %#x\n", sid, mode, (mode >> 9) & 0x20, r);
    return r;
}
kern_return_t shaped(void *connect, const void *region, uint32_t options, uint32_t index)
{
    const kern_return_t r = IOAccelSetSurfaceFramebufferShape(connect, region, options, index);
    int16_t bounds[4];
    memcpy(bounds, (const char *)region + 4, sizeof bounds);
    pthread_mutex_lock(&lock);
    for (Entry &e : table)
        if (e.sid && e.connection == connect && bounds[2] > 0 && bounds[3] > 0) e.width = bounds[2], e.height = bounds[3];
    pthread_mutex_unlock(&lock);
    fprintf(stderr, "rig: window is %dx%d -> %#x\n", bounds[2], bounds[3], r);
    return r;
}
__attribute__((used, section("__DATA,__interpose"))) struct {const void *with, *what;} interposed[] = {
    {(const void *)created, (const void *)IOAccelCreateSurface}, {(const void *)shaped, (const void *)IOAccelSetSurfaceFramebufferShape}};
}
extern "C" kern_return_t rig_IOConnectCallScalarMethod(mach_port_t connection, uint32_t selector, const uint64_t *in, uint32_t inCount, uint64_t *out, uint32_t *outCount)
{
    if (connection != 0x7777) return IOConnectCallScalarMethod(connection, selector, in, inCount, out, outCount);
    pthread_mutex_lock(&lock);
    kern_return_t r = kIOReturnUnsupported;
    const uint32_t sid = inCount ? uint32_t(in[0]) : 0;
    if (selector == 20 && *outCount >= 4) {
        const Entry *e = sid ? find(sid, false) : nullptr;
        out[0] = e != nullptr, out[1] = e ? e->width : 0, out[2] = e ? e->height : 0, out[3] = e ? (e->mode ? e->mode : e->flags) : 0;
        *outCount = 4, r = 0;
    } else if (selector == 21 && inCount == 4) {
        r = kIOReturnBadArgument;
        IOSurfaceRef a = IOSurfaceLookupFromMachPort(mach_port_t(in[1])), b = IOSurfaceLookupFromMachPort(mach_port_t(in[2]));
        Entry *e = sid && a && b ? find(sid, true) : nullptr;
        if (e) {
            e->registered = true, e->mode = in[3], out[0] = e->generation = nextGeneration++, *outCount = 1, r = 0;
            fprintf(stderr, "rig: window surface %#x takes two pictures of %zux%zu, generation %llu\n", sid, IOSurfaceGetWidth(a), IOSurfaceGetHeight(b), e->generation);
        }
        if (a) CFRelease(a);
        if (b) CFRelease(b);
    } else if (selector == 22 && inCount == 2) {
        if (Entry *e = find(sid, false); e && e->registered && e->generation == in[1]) e->registered = false, e->generation = e->mode = 0;
        fprintf(stderr, "rig: window surface %#x gives its pictures back\n", sid);
        r = 0;
    }
    pthread_mutex_unlock(&lock);
    if (r) fprintf(stderr, "rig: REFUSED surface call %u -> %#x\n", selector, r);
    return r;
}

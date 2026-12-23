#include "hostkit.h"
#include <string>
#include <vector>
struct HostThread { uint64_t wake = 0; pthread_cond_t cv = PTHREAD_COND_INITIALIZER; bool done = false; std::string name; void (*body)(void *, wait_result_t) = nullptr; void *arg = nullptr; };
static pthread_mutex_t gBig = PTHREAD_MUTEX_INITIALIZER;
static std::vector<HostThread *> gThreads;
static HostThread *gRunning;
static thread_local HostThread *tSelf;
static uint64_t gNow = 1000000000ull;
static std::string gLog;
static std::vector<std::pair<std::string, uint32_t>> gArgs;
const void *gIOServicePlane;

static void handOver()   // gBig held
{
    HostThread *next = nullptr;
    for (HostThread *t : gThreads) if (!t->done && (!next || t->wake < next->wake)) next = t;
    if (!next) { printf("no thread left\n"); exit(0); }
    if (next->wake > gNow) gNow = next->wake;
    gRunning = next;
    pthread_cond_signal(&next->cv);
}
static void waitForTurn() { while (gRunning != tSelf) pthread_cond_wait(&tSelf->cv, &gBig); }
static void *trampoline(void *p)
{
    tSelf = static_cast<HostThread *>(p);
    pthread_mutex_lock(&gBig); waitForTurn(); pthread_mutex_unlock(&gBig);
    tSelf->body(tSelf->arg, 0);
    thread_terminate(tSelf);
    return nullptr;
}
int kernel_thread_start(void (*body)(void *, wait_result_t), void *arg, thread_t *out)
{
    auto *t = new HostThread; t->body = body; t->arg = arg;
    pthread_mutex_lock(&gBig); t->wake = gNow; gThreads.push_back(t); pthread_mutex_unlock(&gBig);
    pthread_t p; pthread_create(&p, nullptr, trampoline, t); pthread_detach(p);
    *out = t;
    return 0;
}
void thread_set_thread_name(thread_t t, const char *n) { t->name = n; }
thread_t current_thread() { return tSelf; }
int thread_terminate(thread_t t)
{
    pthread_mutex_lock(&gBig); t->done = true; handOver(); pthread_mutex_unlock(&gBig);
    pthread_exit(nullptr);
}
void IOSleep(unsigned ms)
{
    pthread_mutex_lock(&gBig); tSelf->wake = gNow + ms * 1000000ull; handOver(); waitForTurn(); pthread_mutex_unlock(&gBig);
}
void IODelay(unsigned us) { gNow += us * 1000ull; }
uint64_t mach_absolute_time() { return gNow; }
void IOLog(const char *f, ...)
{
    char line[2048]; va_list a; va_start(a, f); vsnprintf(line, sizeof line, f, a); va_end(a);
    printf("%10.3f %-16s %s", double(gNow - 1000000000ull) / 1e9, tSelf ? tSelf->name.c_str() : "", line);
    gLog += line;
}
const char *host_log() { return gLog.c_str(); }
unsigned host_count(const char *text) { unsigned n = 0; for (size_t at = 0; (at = gLog.find(text, at)) != std::string::npos; ++at) ++n; return n; }
void host_begin(const char *name) { tSelf = new HostThread; tSelf->name = name; tSelf->wake = gNow; gThreads.push_back(tSelf); gRunning = tSelf; setvbuf(stdout, nullptr, _IOLBF, 0); }
void host_boot_arg(const char *name, uint32_t value) { gArgs.emplace_back(name, value); }
int PE_parse_boot_argn(const char *name, void *to, int size)
{
    for (auto &a : gArgs) if (a.first == name) { memcpy(to, &a.second, size < 4 ? size : 4); return 1; }
    return 0;
}
IOService *IOService::getPlatform() { static IOService s; return &s; }

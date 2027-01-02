// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of the whole driver: BaldurBluetooth.cpp, BtDaemons.c and BtTty.c as they are built for the kernel, on a small fake kernel (fake_kernel.h),
// with BoardSim.h behind their register accesses (the windows are memory without access rights; the fault handler carries out each load and
// store on the model) and clients on /dev/cu.BLTH in threads of their own. Virtual time: the worker's accesses, delays and sleeps move it.
// Built and run by run.sh; every scenario in a process of its own.
#include "fake_kernel.h"
#include "BoardSim.h"
#include "../BtTransport.h"
#include <atomic>
#include <csignal>
#include <functional>
#include <mutex>
#include <random>
#include <thread>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace baldurbt;
using namespace sim;
extern "C" void baldur_bluetooth_start(void);
extern "C" bool baldur_bluetooth_rest(bool rest, const char **why);
extern "C" void baldur_bluetooth_early(void);

static std::atomic<int> failures;
#define CHECK(c) do { if (!(c)) { if (++failures <= 6) std::printf("  FAIL %s:%d: %s\n", __FILE_NAME__, __LINE__, #c); } } while (0)

// ------------------------------------------------------------------------------------------------------------ the machine
static Board *gBoard;
static std::recursive_mutex gBoardLock;
static uintptr_t gVa[kWinCount];
static std::map<std::string, uint32_t> gArgs;
static std::map<std::string, std::string> gStrings;
static std::vector<std::string> gLog;
static std::mutex gLogLock;
static bool gVerbose;
static int gPowerRc, gIrqRc;
static unsigned gPowerGets, gFlushes, gDumps;
static void (*gIrqHandler)(void *);
static void *gIrqContext;
static std::atomic<unsigned> gIrqs, gThreadCount, gSleeps;
static unsigned gSleepUs;   // real time of an IOSleep, for a test that has to act while the driver waits

struct fk_thread {
  void *event = nullptr;
  bool woken = false, timed = false;
  uint64_t deadline = 0;
  int off = 0;   // interrupts disabled
};
static std::mutex gWait;
static std::vector<fk_thread *> gThreads;
static thread_local fk_thread *tSelf;
struct fk_lock {
  pthread_mutex_t m;
};
struct fk_group {
  int x;
};

static void deliverInterrupts()
{
  if (!gIrqHandler || current_thread()->off) return;
  bool on;
  {
    std::lock_guard<std::recursive_mutex> g(gBoardLock);
    on = gBoard->interrupt();
  }
  if (!on) return;
  ++gIrqs;
  ++current_thread()->off;
  gIrqHandler(gIrqContext);
  --current_thread()->off;
}
static void pass(uint64_t ns)
{
  {
    std::lock_guard<std::recursive_mutex> g(gBoardLock);
    gBoard->pass(ns);
  }
  deliverInterrupts();
}

extern "C" {
uint64_t fk_now_ns(void)
{
  std::lock_guard<std::recursive_mutex> g(gBoardLock);
  return gBoard->ns;
}
void IOLog(const char *format, ...)
{
  char line[1024];
  va_list a;
  va_start(a, format);
  vsnprintf(line, sizeof line, format, a);
  va_end(a);
  std::lock_guard<std::mutex> g(gLogLock);
  gLog.push_back(line);
  if (gVerbose) std::printf("    %s", line);
}
void IODelay(unsigned us) { pass(uint64_t(us) * 1000); }
void IOSleep(unsigned ms)
{
  ++gSleeps;
  pass(uint64_t(ms) * 1100000);
  if (gSleepUs) usleep(gSleepUs);
  else sched_yield();
}
boolean_t PE_parse_boot_argn(const char *name, void *out, int size)
{
  const auto it = gArgs.find(name);
  if (it == gArgs.end()) return FALSE;
  std::memcpy(out, &it->second, size_t(size) < 4 ? size_t(size) : 4);
  return TRUE;
}
boolean_t PE_parse_boot_arg_str(const char *name, char *out, int size)
{
  const auto it = gStrings.find(name);
  if (it == gStrings.end()) return FALSE;
  strlcpy(out, it->second.c_str(), size_t(size));
  return TRUE;
}
void boot_log_flush_now(void) { ++gFlushes; }
boolean_t ml_set_interrupts_enabled(boolean_t on)
{
  fk_thread *t = current_thread();
  const boolean_t was = t->off == 0;
  t->off = on ? 0 : 1;
  return was;
}

thread_t current_thread(void)
{
  if (!tSelf) {
    tSelf = new fk_thread;
    std::lock_guard<std::mutex> g(gWait);
    gThreads.push_back(tSelf);
  }
  return tSelf;
}
kern_return_t kernel_thread_start(void (*body)(void *, wait_result_t), void *context, thread_t *out)
{
  ++gThreadCount;
  std::thread([=] { body(context, 0); }).detach();
  *out = nullptr;
  return KERN_SUCCESS;
}
void thread_deallocate(thread_t) {}
kern_return_t thread_terminate(thread_t) { return KERN_SUCCESS; }
void thread_set_thread_name(thread_t, const char *) {}
int assert_wait_timeout(event_t event, int, unsigned interval, unsigned long long scale)
{
  fk_thread *t = current_thread();
  const uint64_t now = fk_now_ns();
  std::lock_guard<std::mutex> g(gWait);
  CHECK(!t->event);
  t->event = event;
  t->woken = false;
  t->timed = interval != 0;
  t->deadline = now + interval * scale;
  return THREAD_WAITING;
}
int clear_wait(thread_t t, int)
{
  std::lock_guard<std::mutex> g(gWait);
  t->event = nullptr;
  return 0;
}
// The CPU idles: virtual time goes on, the interrupt may come.
static uint64_t gIdleNs = 5000;
int thread_block(void *)
{
  fk_thread *t = current_thread();
  CHECK(!t->off);
  for (unsigned i = 0;; ++i) {
    const uint64_t now = fk_now_ns();
    {
      std::lock_guard<std::mutex> g(gWait);
      if (t->woken || !t->event) {
        t->event = nullptr;
        return THREAD_AWAKENED;
      }
      if (t->timed && now >= t->deadline) {
        t->event = nullptr;
        return THREAD_TIMED_OUT;
      }
    }
    pass(gIdleNs);
    if (i % 8 == 0) usleep(1);
    else sched_yield();
  }
}
void thread_wakeup_prim(event_t event, int, int)
{
  std::lock_guard<std::mutex> g(gWait);
  for (fk_thread *t : gThreads)
    if (t->event == event) t->woken = true;
}

IOLock *IOLockAlloc(void)
{
  fk_lock *l = new fk_lock;
  pthread_mutexattr_t a;
  pthread_mutexattr_init(&a);
  pthread_mutexattr_settype(&a, PTHREAD_MUTEX_ERRORCHECK);
  pthread_mutex_init(&l->m, &a);
  return l;
}
void IOLockLock(IOLock *l) { CHECK(!pthread_mutex_lock(&l->m)); }
void IOLockUnlock(IOLock *l)
{
  CHECK(!pthread_mutex_unlock(&l->m));
  deliverInterrupts();
}
int IOLockSleep(IOLock *l, void *event, int)
{
  (void)assert_wait_timeout(event, 0, 0, 0);
  IOLockUnlock(l);
  const int r = thread_block(nullptr);
  IOLockLock(l);
  return r;
}
int IOLockSleepDeadline(IOLock *l, void *event, uint64_t deadline, int)
{
  const uint64_t now = fk_now_ns();
  (void)assert_wait_timeout(event, 0, deadline > now ? unsigned(deadline - now) : 1, 1);
  IOLockUnlock(l);
  const int r = thread_block(nullptr);
  IOLockLock(l);
  return r;
}
IOSimpleLock *IOSimpleLockAlloc(void) { return IOLockAlloc(); }
void IOSimpleLockLock(IOSimpleLock *l)
{
  CHECK(current_thread()->off);   // taken with interrupts on, its own handler could deadlock on it
  CHECK(!pthread_mutex_lock(&l->m));
}
void IOSimpleLockUnlock(IOSimpleLock *l) { CHECK(!pthread_mutex_unlock(&l->m)); }
IOInterruptState IOSimpleLockLockDisableInterrupt(IOSimpleLock *l)
{
  const int was = current_thread()->off;
  current_thread()->off = 1;
  CHECK(!pthread_mutex_lock(&l->m));
  return was;
}
void IOSimpleLockUnlockEnableInterrupt(IOSimpleLock *l, IOInterruptState s)
{
  CHECK(!pthread_mutex_unlock(&l->m));
  current_thread()->off = s;
  deliverInterrupts();
}
IOReturn armcpu_spi_attach(uint32_t intid, bool edge, void (*handler)(void *), void *context, uint32_t *readback, uint64_t *)
{
  CHECK(intid == 619 && !edge);
  *readback = 0x12345678;
  if (gIrqRc) return gIrqRc;
  gIrqHandler = handler;
  gIrqContext = context;
  return 0;
}

lck_grp_t *lck_grp_alloc_init(const char *, void *) { return new fk_group; }
void lck_grp_free(lck_grp_t *g) { delete g; }
void lck_mtx_init(lck_mtx_t *m, lck_grp_t *, void *)
{
  pthread_mutexattr_t a;
  pthread_mutexattr_init(&a);
  pthread_mutexattr_settype(&a, PTHREAD_MUTEX_ERRORCHECK);
  pthread_mutex_init(&m->m, &a);
}
void lck_mtx_lock(lck_mtx_t *m) { CHECK(!pthread_mutex_lock(&m->m)); }
void lck_mtx_unlock(lck_mtx_t *m) { CHECK(!pthread_mutex_unlock(&m->m)); }
int msleep(void *channel, lck_mtx_t *m, int, const char *, struct timespec *ts)
{
  const uint64_t interval = ts ? uint64_t(ts->tv_sec) * 1000000000ull + uint64_t(ts->tv_nsec) : 0;
  (void)assert_wait_timeout(channel, 0, interval ? 1u : 0u, interval);
  if (m) lck_mtx_unlock(m);
  fk_thread *t = current_thread();
  int rc = 0;
  for (;;) {   // a client: it waits in real time and reads the virtual clock, which only the worker moves
    const uint64_t now = fk_now_ns();
    {
      std::lock_guard<std::mutex> g(gWait);
      if (t->woken || !t->event) break;
      if (t->timed && now >= t->deadline) {
        rc = EWOULDBLOCK;
        break;
      }
    }
    usleep(5);
  }
  {
    std::lock_guard<std::mutex> g(gWait);
    t->event = nullptr;
  }
  if (m) lck_mtx_lock(m);
  return rc;
}
void wakeup(void *channel) { thread_wakeup_prim(channel, 0, 0); }

int uiomove(const char *p, int n, struct uio *u)
{
  if (u->to_kernel) std::memcpy(const_cast<char *>(p), u->at, size_t(n));
  else std::memcpy(u->at, p, size_t(n));
  u->at += n;
  u->left -= n;
  return 0;
}
void selrecord(struct proc *, struct selinfo *, void *) {}
void selwakeup(struct selinfo *) {}
static const struct cdevsw *gDevice;
static unsigned gNodeTries, gNodeAfter;
int cdevsw_add(int, const struct cdevsw *d)
{
  gDevice = d;
  return 30;
}
int cdevsw_setkqueueok(int, const struct cdevsw *, int) { return 0; }
void *devfs_make_node(dev_t, int, uid_t, gid_t, int mode, const char *name, ...)
{
  CHECK(mode == 0600 && !std::strcmp(name, "cu.BLTH"));
  return ++gNodeTries > gNodeAfter ? &gNodeTries : nullptr;
}
int sysctl__kern_children, sysctl__debug_children;
static std::map<std::string, struct sysctl_oid *> gSysctls;
void sysctl_register_oid(struct sysctl_oid *o)
{
  CHECK(o->oid_parent == (!std::strncmp(o->oid_name, "baldur_", 7) ? &sysctl__debug_children : &sysctl__kern_children));
  gSysctls[o->oid_name] = o;
}
void sysctl_unregister_oid(struct sysctl_oid *o) { gSysctls.erase(o->oid_name); }
int fk_sysctl_out(struct sysctl_req *r, const void *p, size_t n)
{
  if (r->oldptr) std::memcpy(r->oldptr, p, n);
  r->oldlen = n;
  return 0;
}
int sysctl_io_number(struct sysctl_req *r, long long now, size_t n, void *wanted, int *changed)
{
  fk_sysctl_out(r, &now, n);
  if (!r->newptr) return 0;
  *changed = std::memcmp(r->newptr, &now, n) != 0;
  std::memcpy(wanted, r->newptr, n);
  return 0;
}
int sysctl_handle_string SYSCTL_HANDLER_ARGS { return fk_sysctl_out(req, arg1, size_t(arg2)); }

// The processes. A signal removes its target, and launchd's answer to that is gLaunchd.
static std::mutex gProcLock;
static std::vector<proc_t> gProcs, gAllProcs;
static std::vector<int> gKilled;
static std::atomic<unsigned> gWalks;
static void (*gAfterWalk)();   // once, after the first look at the process list
static void (*gLaunchd)(const struct proc &gone);
static void spawn(int pid, const char *name)
{
  proc_t p = new struct proc();
  p->pid = pid;
  strlcpy(p->name, name, sizeof p->name);
  std::lock_guard<std::mutex> g(gProcLock);
  gProcs.push_back(p);
  gAllProcs.push_back(p);
}
void proc_iterate(unsigned flags, int (*callout)(proc_t, void *), void *arg, int (*filter)(proc_t, void *), void *filterArg)
{
  CHECK(flags == (PROC_ALLPROCLIST | PROC_NOWAITTRANS) && filter);
  {
    std::lock_guard<std::mutex> g(gProcLock);
    for (proc_t p : gProcs)
      if (filter(p, filterArg)) CHECK(callout(p, arg) == PROC_RETURNED);
  }
  if (++gWalks == 2 && gAfterWalk) gAfterWalk();
}
proc_t proc_find(int pid)
{
  std::lock_guard<std::mutex> g(gProcLock);
  for (proc_t p : gProcs)
    if (p->pid == pid) return ++p->references, p;
  return nullptr;
}
int proc_rele(proc_t p)
{
  CHECK(p->references-- == 1);
  return 0;
}
void psignal(proc_t p, int signum)
{
  CHECK(signum == SIGKILL && p->references == 1 && p->pid != 1);
  {
    std::lock_guard<std::mutex> g(gProcLock);
    gKilled.push_back(p->pid);
    std::erase(gProcs, p);
  }
  if (gLaunchd) gLaunchd(*p);
}
static std::vector<int> killed()
{
  std::lock_guard<std::mutex> g(gProcLock);
  return gKilled;
}

// package/BaldurWifi's power sequencer
int iceland_wcn_power_get(unsigned radio)
{
  CHECK(radio == 1);
  ++gPowerGets;
  std::lock_guard<std::recursive_mutex> g(gBoardLock);
  if (!gBoard->btEn) (void)gBoard->power(true);
  return gPowerRc;
}
int iceland_wcn_bt_reset(bool high)
{
  CHECK(!high);
  std::lock_guard<std::recursive_mutex> g(gBoardLock);
  return gBoard->power(high);
}
void iceland_wcn_power_dump(const char *) { ++gDumps; }

// The firmware files (BtFirmware.c has its own test).
static int gFwNotReady;
int baldur_bluetooth_fw_open(const char **partition)
{
  if (gFwNotReady && gFwNotReady--) return 1;
  *partition = "bluetooth_b";
  return 0;
}
int baldur_bluetooth_fw_load(const char *name, uint32_t max, uint8_t **data, uint32_t *bytes, const char **from)
{
  std::lock_guard<std::recursive_mutex> g(gBoardLock);
  const auto it = gBoard->chip.files.find(name);
  *data = nullptr;
  *bytes = 0;
  if (it == gBoard->chip.files.end() || it->second.empty() || it->second.size() > max) return 3;
  *bytes = uint32_t(it->second.size());
  *data = static_cast<uint8_t *>(malloc(*bytes));
  std::memcpy(*data, it->second.data(), *bytes);
  *from = "bluetooth_b";
  return 0;
}
void baldur_bluetooth_fw_free(uint8_t *data, uint32_t) { free(data); }
void baldur_bluetooth_fw_close(void) {}
const char *baldur_bluetooth_fw_error(int e) { return e ? "error" : "ok"; }
}

const IORegistryPlane *gIODTPlane;
static IORegistryEntry gChosen, gRadioNode, gDefaults;
static bool gHaveRadioNode = true;
static std::vector<IOService *> gServices;
IORegistryEntry *IORegistryEntry::fromPath(const char *path, const IORegistryPlane *)
{
  if (!std::strcmp(path, "/chosen")) return &gChosen;
  if (!std::strcmp(path, "/defaults")) return &gDefaults;
  if (!std::strcmp(path, "/arm-io/bluetooth") && gHaveRadioNode) return &gRadioNode;
  return nullptr;
}
void IOService::registerService()
{
  CHECK(attached);
  registered = true;
  gServices.push_back(this);
}
IOService *IOService::copyMatchingService(OSDictionary *d)
{
  for (IOService *s : gServices)
    if (s->name == d->name) return s;
  return nullptr;
}
IODeviceMemory *IODeviceMemory::withRange(uint64_t base, uint64_t bytes)
{
  IODeviceMemory *m = new IODeviceMemory;
  m->base = base;
  m->bytes = bytes;
  return m;
}
IOMemoryMap *IODeviceMemory::map(int)
{
  for (unsigned i = 0; i < kWinCount; ++i)
    if (base == kWinBase[i]) {
      CHECK(bytes == kWinBytes[i] && !gVa[i]);
      gVa[i] = uintptr_t(mmap(nullptr, bytes, PROT_NONE, MAP_ANON | MAP_PRIVATE, -1, 0));
      return new IOMemoryMap{gVa[i]};
    }
  return nullptr;
}

// A load or store of the driver in one of the windows.
static void onFault(int signal, siginfo_t *info, void *context)
{
  auto &s = static_cast<ucontext_t *>(context)->uc_mcontext->__ss;
  const uintptr_t at = uintptr_t(info->si_addr);
  for (unsigned i = 0; i < kWinCount; ++i) {
    if (!gVa[i] || at < gVa[i] || at - gVa[i] >= kWinBytes[i]) continue;
    const uint32_t insn = *reinterpret_cast<const uint32_t *>(s.__pc), rt = insn & 31;
    uint64_t *reg = rt < 29 ? &s.__x[rt] : rt == 29 ? &s.__fp : rt == 30 ? &s.__lr : nullptr;
    if (at & 3) break;
    std::lock_guard<std::recursive_mutex> g(gBoardLock);
    if ((insn & 0xffc00000u) == 0xb9400000u) {
      const uint32_t v = gBoard->read(i, uint32_t(at - gVa[i]));
      if (reg) *reg = v;
    } else if ((insn & 0xffc00000u) == 0xb9000000u) {
      gBoard->write(i, uint32_t(at - gVa[i]), reg ? uint32_t(*reg) : 0);
    } else {
      break;
    }
    s.__pc += 4;
    return;
  }
  std::signal(signal, SIG_DFL);
}

// ------------------------------------------------------------------------------------------------------------ a client
struct Client {
  struct proc process = {77, "test", 0};
  uint64_t slowest = 0;   // the longest wait for an answer, virtual microseconds
  int open() { return gDevice->d_open(0, FREAD | FWRITE, 0, &process); }
  int close() { return gDevice->d_close(0, 0, 0, &process); }
  int ioctl(u_long command, void *data) { return gDevice->d_ioctl(0, command, static_cast<caddr_t>(data), 0, &process); }
  int write(const Bytes &b)
  {
    Bytes copy = b;
    struct uio u = {copy.data(), (long long)copy.size(), 1};
    return gDevice->d_write(0, &u, 0);
  }
  // Up to `max` bytes, what there is within the time; an errno comes back negative.
  long read(uint8_t *to, size_t max, unsigned ms)
  {
    const uint64_t until = fk_now_ns() + uint64_t(ms) * 1000000;
    while (!gDevice->d_select(0, FREAD, nullptr, &process)) {
      if (fk_now_ns() >= until) return 0;
      usleep(5);
    }
    struct uio u = {to, (long long)max, 0};
    const int e = gDevice->d_read(0, &u, IO_NDELAY);
    return e ? -e : long(max) - long(u.left);
  }
  Bytes held;
  int lastError = 0;
  // One whole packet, or nothing.
  Bytes packet(unsigned ms = 2000)
  {
    const uint64_t t0 = fk_now_ns(), until = t0 + uint64_t(ms) * 1000000;
    for (;;) {
      const size_t header = held.empty() ? 1 : 1 + h4HeaderLength(held[0]);
      if (!held.empty() && (header == 1 || held[0] == kH4PeriEvent)) {
        if (++failures <= 6) std::printf("  FAIL the client lost the framing at %02x\n", held[0]);
        held.clear();
        return {};
      }
      if (held.size() >= header && !held.empty()) {
        const size_t whole = header + h4BodyLength(held[0], &held[1]);
        if (held.size() >= whole) {
          Bytes p(held.begin(), held.begin() + long(whole));
          held.erase(held.begin(), held.begin() + long(whole));
          const uint64_t took = (fk_now_ns() - t0) / 1000;
          if (took > slowest) slowest = took;
          return p;
        }
      }
      uint8_t block[700];
      const uint64_t now = fk_now_ns();
      if (now >= until) return {};
      const long n = read(block, sizeof block, unsigned((until - now) / 1000000 + 1));
      if (n < 0) {
        lastError = int(-n);
        return {};
      }
      held.insert(held.end(), block, block + n);
    }
  }
  // The answer to a command: its return parameters.
  Bytes command(uint16_t opcode, const Bytes &params = {}, unsigned ms = 2000)
  {
    Bytes c = {1, uint8_t(opcode), uint8_t(opcode >> 8), uint8_t(params.size())};
    c.insert(c.end(), params.begin(), params.end());
    if (int e = write(c)) {
      lastError = e;
      return {};
    }
    for (;;) {
      const Bytes p = packet(ms);
      if (p.empty()) return {};
      if (p[0] == 4 && p[1] == kEvCommandComplete && le16(&p[4]) == opcode) return Bytes(p.begin() + 6, p.end());
    }
  }
};
static int sysctl(const char *name, void *out)
{
  struct sysctl_oid *o = gSysctls.at(name);
  struct sysctl_req r = {out, nullptr, 0};
  return o->oid_handler(o, o->oid_arg1, o->oid_arg2, &r);
}
static int turn(const char *name, uint32_t to)
{
  struct sysctl_oid *o = gSysctls.at(name);
  struct sysctl_req r = {nullptr, &to, 0};
  return o->oid_handler(o, o->oid_arg1, o->oid_arg2, &r);
}
static bool logged(const char *text)
{
  std::lock_guard<std::mutex> g(gLogLock);
  for (const std::string &l : gLog)
    if (l.find(text) != std::string::npos) return true;
  return false;
}
static bool waitLogged(const char *text)
{
  for (unsigned i = 0; i < 40000; ++i) {
    if (logged(text)) return true;
    usleep(1000);
  }
  return false;
}
template <class F> static auto board(F &&f)
{
  std::lock_guard<std::recursive_mutex> g(gBoardLock);
  return f(*gBoard);
}

// ------------------------------------------------------------------------------------------------------------ the scenarios
static void checkClean()
{
  for (proc_t p : gAllProcs) CHECK(p->references == 0);   // one that is kept would never finish its exit
  board([](Board &b) {
    CHECK(b.unclocked == 0 && b.badPinWrites == 0 && b.votesCleared == 0 && b.overruns == 0 && b.chip.junk == 0);
    return 0;
  });
  // The unit's address appears nowhere in the log.
  const Bytes &a = gChosen.properties["mac-address-bluetooth0"].bytes;
  if (a.size() == 6) {
    char plain[20], colon[20], reverse[20];
    std::snprintf(plain, sizeof plain, "%02x%02x%02x", a[3], a[4], a[5]);
    std::snprintf(colon, sizeof colon, "%02x:%02x:%02x", a[3], a[4], a[5]);
    std::snprintf(reverse, sizeof reverse, "%02x%02x%02x", a[5], a[4], a[3]);
    CHECK(!logged(plain) && !logged(colon) && !logged(reverse));
  }
}

// What the running chip does for the tests: ACL packets come back, two vendor-free commands start a stream of events.
static uint64_t gStreamed;
static void echo(Chip &chip)
{
  chip.host = [](Chip &c, const Bytes &f) {
    if (f[0] == kH4Acl) {
      c.packets.push_back({c.baud, f});
      return true;
    }
    if (f[0] == kH4Command && le16(&f[1]) == 0x2042) {
      c.reply(0x2042, {0x00});
      for (unsigned i = 0; i < 200; ++i) {
        Bytes e = {4, 0x3e, 40, 0x0d, 1};
        while (e.size() < 43) e.push_back(uint8_t(gStreamed));
        ++gStreamed;
        c.packets.push_back({c.baud, e});
      }
      return true;
    }
    if (f[0] == kH4Command && le16(&f[1]) == 0x1002) {
      Bytes r(65, 0);
      c.reply(0x1002, r);
      return true;
    }
    return false;
  };
}

static void talk(Client &c, unsigned rounds, unsigned seed)
{
  CHECK(c.command(kOpReset) == Bytes{0});
  CHECK(c.command(0xfc79) == (Bytes{0, 0xb8, 1, 0, 1, 1, 0}));   // the shim: a Broadcom chip
  CHECK(c.command(0xfce2, {1, 2, 3, 4}) == (Bytes{1, 1, 2, 3, 4}));
  CHECK(c.command(0xfd1b) == (Bytes{1, 0, 0}));
  CHECK(c.command(kOpReadLocalVersion).size() == 9);
  const Bytes supported = c.command(0x1002);
  CHECK(supported.size() == 65 && (supported[19] & 0x0c) == 0x0c);
  std::mt19937 random(seed);
  Bytes back, sent;
  for (unsigned i = 0; i < rounds; ++i) {
    const unsigned n = random() % (i % 7 ? 300 : 1021);
    Bytes acl = {2, 0x01, 0x00, uint8_t(n), uint8_t(n >> 8)};
    while (acl.size() < 5 + n) acl.push_back(uint8_t(random()));
    CHECK(c.write(acl) == 0);
    sent.insert(sent.end(), acl.begin(), acl.end());
    if (i % 5 == 4 || i + 1 == rounds)
      while (back.size() < sent.size()) {
        const Bytes p = c.packet();
        CHECK(!p.empty());
        if (p.empty()) return;
        if (p[0] == 2) back.insert(back.end(), p.begin(), p.end());
      }
  }
  CHECK(back == sent);
}

static void level0()
{
  gArgs.erase("baldur-bt");
  baldur_bluetooth_start();
  gArgs["baldur-bt"] = 0;
  baldur_bluetooth_start();
  usleep(50000);
  CHECK(gLog.empty() && !gThreadCount && !gVa[0] && !gDevice && gServices.empty() && !gPowerGets && !gWalks);
}
static void lookOnly(bool clocks)
{
  gArgs["baldur-bt"] = 1;
  if (clocks) gBoard->gcc[kGccVote] = kVoteBits;
  baldur_bluetooth_start();
  baldur_bluetooth_start();   // a second call does nothing
  CHECK(waitLogged("look only: done"));
  CHECK(gBoard->writes == 0 && gBoard->powerOns == 0 && gBoard->powerOffs == 0 && gPowerGets == 0 && gDumps == 1);
  CHECK(!gDevice && gServices.empty() && gThreadCount == 1 && gBoard->unclocked == 0 && !gWalks && gKilled.empty());
  CHECK(logged(clocks ? "FIFO interface on" : "its clocks are off"));
}

static void full(bool ibs, bool noIrq)
{
  gBoard->chip.ibs = ibs;
  gIrqRc = noIrq ? 5 : 0;
  gFwNotReady = 2;
  gNodeAfter = 3;
  echo(gBoard->chip);
  baldur_bluetooth_start();
  while (!gDevice || gServices.empty()) usleep(100);
  Client tool;
  CHECK(tool.open() == 0);   // waits for the bring-up
  IOService *radio = gServices[0];
  CHECK(radio->name == "bluetooth" && radio->registered && radio->properties["transport-encoding"].bytes == (Bytes{3, 0, 0, 0}));
  CHECK(radio->properties["transport-speed"].bytes == (Bytes{0x00, 0xd4, 0x30, 0x00}));   // 3200000
  const Bytes address = radio->properties["local-mac-address"].bytes;
  CHECK(address.size() == 6 && gRadioNode.properties["local-mac-address"].bytes == address && (address[0] & 3) == 2);
  CHECK(gChosen.properties["mac-address-bluetooth0"].bytes == address && !logged("vmm-hide"));
  for (unsigned i = 0; i < 6; ++i) CHECK(board([&](Board &b) { return b.chip.address[i]; }) == address[5 - i]);
  int boot = -1;
  char build[64] = {};
  CHECK(sysctl("qbt_boot", &boot) == 0 && boot == 0 && sysctl("qbt_firmware", build) == 0 && !std::strcmp(build, "BTFW1"));
  CHECK(tool.open() == EBUSY);   // one client at a time
  uint64_t speed = 3000000;
  CHECK(tool.ioctl(0x2000740d, nullptr) == 0 && tool.ioctl(0x80085402, &speed) == 0 && tool.ioctl(0x12345678, nullptr) == ENOTTY);
  talk(tool, 10, 1);
  CHECK(tool.ioctl(0x2000745e, nullptr) == 0);   // TIOCDRAIN
  CHECK(tool.close() == 0);
  if (ibs) board([](Board &b) { return b.chip.nvmDecidesIbs = false; });   // the running firmware sleeps all the same
  Client daemon;
  for (unsigned session = 0; session < 4; ++session) {
    CHECK(daemon.open() == 0);
    talk(daemon, 60, session);
    // A stream of events that nobody reads to the end: the next session starts with a whole packet all the same.
    CHECK(daemon.command(0x2042, {1, 0, 0, 0, 0, 0}) == Bytes{0});
    for (unsigned i = 0; i < 20 + 13 * session; ++i) CHECK(daemon.packet().size() == 43);
    uint8_t some[17];
    (void)daemon.read(some, sizeof some, 100);
    daemon.held.clear();
    CHECK(daemon.close() == 0);
  }
  CHECK(daemon.open() == 0);
  while (!daemon.packet(100).empty()) {}   // what is left of the last stream
  daemon.slowest = 0;
  // A keyboard's report every 7.5 ms while the worker sleeps: the interrupt brings it. The time is what the client sees.
  uint64_t worst = 0;
  const unsigned irqs = gIrqs;
  unsigned late = 0;   // the Mac itself holds a thread back now and then: a few may be late
  for (unsigned i = 0; i < 40; ++i) {
    const uint64_t due = board([&](Board &b) { return b.ns; }) + 7500000;
    while (fk_now_ns() < due) usleep(20);
    const uint64_t t0 = board([&](Board &b) {
      b.chip.packets.push_back({b.chip.baud, {2, 0x40, 0x20, 12, 0, 8, 0, 4, 0, 0x1b, 0x20, 0, 0, 4, 0, 0, uint8_t(i)}});
      return b.ns;
    });
    const Bytes p = daemon.packet();
    CHECK(p.size() == 17 && p[16] == i);
    const uint64_t took = (fk_now_ns() - t0) / 1000;
    if (took > worst) worst = took;
    if (took >= (noIrq ? 4000 : 400)) ++late;
  }
  std::printf("  40 reports: at most %llu us late, %u interrupts (%u before them); %u wakes of the chip answered of %u\n", (unsigned long long)worst,
              gIrqs - irqs, irqs, board([](Board &b) { return b.chip.wakesAnswered; }), board([](Board &b) { return b.chip.wakesSent; }));
  // One interrupt a byte would be 680; a watermark of a quarter of the FIFO makes about five a report.
  CHECK(noIrq ? gIrqs == 0 : gIrqs - irqs >= 40 && gIrqs - irqs < 340);
  CHECK(late <= 4);
  CHECK(daemon.close() == 0);
  CHECK(logged("the controller is up") && logged("service \"bluetooth\" published") && !logged("FAILED") && !logged("taken down"));
  CHECK(killed() == std::vector<int>{162} && !logged("nobody has opened"));
  CHECK(gFlushes > 5);
  if (ibs) CHECK(board([](Board &b) { return b.chip.wakesAnswered == b.chip.wakesSent && b.chip.wakesSent > 3; }));
}

// Both directions at once from two threads, with a client that reads slowly now and then: nothing is lost.
static void busy()
{
  echo(gBoard->chip);
  baldur_bluetooth_start();
  while (!gDevice) usleep(100);
  Client c;
  CHECK(c.open() == 0);
  constexpr unsigned kPackets = 1500;
  std::mt19937 random(5);
  std::vector<Bytes> packets;
  for (unsigned i = 0; i < kPackets; ++i) {
    const unsigned n = 1 + random() % 1021;
    Bytes acl = {2, 0x01, 0x00, uint8_t(n), uint8_t(n >> 8)};
    while (acl.size() < 5 + n) acl.push_back(uint8_t(random()));
    packets.push_back(acl);
  }
  std::thread writer([&] {
    for (const Bytes &p : packets) CHECK(c.write(p) == 0);
  });
  for (unsigned i = 0; i < kPackets; ++i) {
    const Bytes p = c.packet(20000);
    CHECK(p == packets[i]);
    if (p != packets[i]) break;
    if (i % 300 == 299) {   // the client pauses for 100 ms of its time: the queues fill up to the chip
      const uint64_t until = fk_now_ns() + 100000000;
      while (fk_now_ns() < until) usleep(50);
    }
  }
  writer.join();
  CHECK(c.close() == 0);
  std::printf("  %u packets there and back, rx fifo peak %zu\n", kPackets, board([](Board &b) { return b.rxPeak; }));
}

// The tablet sleeps again and again while a client talks: the serial engine has no clocks then and comes back knowing nothing. Every packet comes back
// all the same, and nobody touches the engine meanwhile (checkClean).
static bool asleep()
{
  return board([](Board &b) { return !(b.g(kGccVote) & kVoteBits); });
}
static void sleeps()
{
  const char *why = nullptr;
  gSleepUs = 50;                                         // the worker is a thread of this Mac: it needs real time as well
  CHECK(baldur_bluetooth_rest(true, &why) && baldur_bluetooth_rest(false, &why) && !gThreadCount);   // before anybody has begun
  echo(gBoard->chip);
  baldur_bluetooth_start();
  while (!gDevice) usleep(100);
  Client c;
  CHECK(c.open() == 0);
  std::atomic<bool> over = false;
  unsigned rests = 0, refused = 0;
  std::thread sleeper([&] {
    while (!over) {
      if (baldur_bluetooth_rest(true, &why)) {
        ++rests;
        CHECK(asleep() && !why);
        board([&](Board &b) { return b.forget(false), 0; });
        IOSleep(rests % 5 ? 3 : 300);                    // now and then longer than the worker's own look
        CHECK(asleep());
      } else {
        ++refused;
        CHECK(why && !asleep());
      }
      CHECK(baldur_bluetooth_rest(false, &why) && !asleep());
      IOSleep(2);
    }
  });
  talk(c, 300, 3);
  over = true;
  sleeper.join();
  std::printf("  %u sleeps, %u refused\n", rests, refused);
  CHECK(rests > 20 && logged("came back without") && !logged("taken down"));
  CHECK(c.close() == 0);
  // An engine that does not come back: the controller goes off, safely, and the next client starts it again.
  CHECK(baldur_bluetooth_rest(true, &why));
  board([](Board &b) { return b.forget(true), 0; });
  CHECK(baldur_bluetooth_rest(false, &why));
  CHECK(waitLogged("has forgotten that it is a UART"));
  CHECK(board([](Board &b) { return !b.btEn; }));
  CHECK(baldur_bluetooth_rest(true, &why) && asleep() && baldur_bluetooth_rest(false, &why));      // off: only the votes go
  board([](Board &b) { return b.fwRevision = 0x0266; });
  CHECK(c.open() == 0);
  talk(c, 10, 4);
  CHECK(c.close() == 0);
}

// The chip listens for devices, calls and answers classic ones, and the tablet sleeps again and again. ways: baldur-bt-sleep.
static void jobs(Chip &chip)
{
  chip.host = [](Chip &c, const Bytes &f) {
    if (f[0] != kH4Command) return false;
    const uint8_t *p = f.data() + 4;
    switch (le16(&f[1])) {
    case 0x2042:
      c.listens = p[0];
      std::memcpy(c.listening, p, 6);
      c.nextReport = 0;
      break;
    case 0x2039:
      if (!p[1]) c.setsOn = 0;
      for (unsigned i = 0; i < p[1]; ++i) {
        const uint8_t *s = p + 2 + 4 * i;
        c.setsOn = uint16_t(p[0] ? c.setsOn | 1u << s[0] : c.setsOn & ~(1u << s[0]));
        if (p[0]) std::memcpy(c.set[s[0]], s + 1, 3);
      }
      break;
    case 0x0c1a: c.classic = p[0]; break;
    default: return false;
    }
    c.reply(le16(&f[1]), {0x00});
    return true;
  };
}
static void nights(uint32_t ways)
{
  const char *why = nullptr;
  gSleepUs = 50;
  gArgs["baldur-bt-sleep"] = ways;
  gBoard->chip.ibs = gBoard->chip.losesWake = true;
  jobs(gBoard->chip);
  baldur_bluetooth_start();
  while (!gDevice) usleep(100);
  Client c;
  CHECK(c.open() == 0);
  CHECK(board([](Board &b) { return b.chip.ibsOn(); }) == ((ways & 1) != 0));
  CHECK(c.command(kOpReset) == Bytes{0});
  CHECK(c.command(0x2042, {1, 1, 0, 0, 0, 0}) == Bytes{0});
  CHECK(c.command(0x2039, {1, 2, 0, 0, 0, 0, 3, 0x10, 0x00, 2}) == Bytes{0});
  CHECK(c.command(0x2039, {1, 1, 5, 0, 0, 0}) == Bytes{0});
  CHECK(c.command(0x2039, {0, 1, 0, 0, 0, 0}) == Bytes{0});
  CHECK(c.command(0x0c1a, {2}) == Bytes{0});
  const auto works = [&] {
    return board([](Board &b) {
      const Chip &k = b.chip;
      return k.listens && k.listening[1] == 1 && k.setsOn == (1u << 3 | 1u << 5) && k.set[3][0] == 0x10 && k.set[3][2] == 2 && k.classic == 2;
    });
  };
  CHECK(works());
  unsigned slept = 0;
  uint32_t last = 0;
  const auto hear = [&](unsigned ms) {   // nothing but reports, and none is missing
    for (;;) {
      const Bytes p = c.packet(ms);
      if (p.empty()) return;
      CHECK(p.size() == 43 && p[1] == 0x3e && (!last || le32(&p[5]) == last + 1));
      if (p.size() != 43) return;
      last = le32(&p[5]);
    }
  };
  for (unsigned i = 0; i < 40; ++i) {
    hear(1);
    CHECK(baldur_bluetooth_rest(true, &why) && !why && asleep());
    const auto before = board([](Board &b) { return b.chip.reports; });
    IOSleep(i % 8 ? 30 : 700);
    board([&](Board &b) { return b.forget(false), 0; });
    const bool quiet = board([](Board &b) { return !b.chip.listens && !b.chip.setsOn && !b.chip.classic; });
    CHECK(quiet == ((ways & 2) != 0) && quiet == (board([](Board &b) { return b.chip.reports; }) == before));
    slept += board([](Board &b) { return b.chip.asleep(); });
    CHECK(baldur_bluetooth_rest(false, &why));
    for (unsigned k = 0; k < 4000 && !works(); ++k) usleep(100);
    CHECK(works());
  }
  std::printf("  the chip slept in %u of 40 sleeps, %u wakes lost, %u asked again\n", slept, board([](Board &b) { return b.chip.lostWakes; }) / 2,
              board([](Board &b) { return b.chip.hostWakes; }));
  CHECK(slept == (ways == 3 ? 40u : 0u));
  CHECK(board([](Board &b) { return b.chip.lostAsleep; }) == 0 && !logged("taken down") && !logged("could not be stopped"));
  char text[420] = {};
  CHECK(sysctl("baldur_bt_sleeps", text) == 0 && std::strstr(text, ways == 3 ? "sleeps of the tablet: 40, the chip slept in 40" : "the chip slept in 0"));
  CHECK(logged(ways == 3 ? "3 of its own jobs stopped" : ways == 1 ? "STAYED AWAKE" : ways ? "its sleep is off" : "0 of its own jobs"));
  // What the client wants while the tablet sleeps comes after what was given back, so the client's word is the last.
  CHECK(baldur_bluetooth_rest(true, &why));
  CHECK(c.write({1, 0x42, 0x20, 6, 0, 0, 0, 0, 0, 0}) == 0);
  IOSleep(30);
  CHECK(baldur_bluetooth_rest(false, &why));
  bool stopped = false;
  for (;;) {
    const Bytes p = c.packet(500);
    if (p.empty()) break;
    if (p[1] == kEvCommandComplete) stopped = le16(&p[4]) == 0x2042;
  }
  CHECK(stopped && board([](Board &b) { return !b.chip.listens && b.chip.setsOn == (1u << 3 | 1u << 5); }));
  // Awake, with nobody listening: the chip sleeps by itself, and a command wakes it. With the switch off it stays awake, and it may sleep again later.
  const auto dozes = [&] {
    for (unsigned k = 0; k < 3000; ++k) {
      if (board([](Board &b) { return b.chip.asleep(); })) return true;
      IOSleep(2);
    }
    return false;
  };
  CHECK(dozes() == ((ways & 1) != 0));
  CHECK(c.command(kOpReadLocalVersion).size() == 9);
  if (ways & 1) {
    CHECK(dozes() && turn("baldur_bt_sleep", 8) == EINVAL && turn("baldur_bt_sleep", ways & 2) == 0);
    for (unsigned k = 0; k < 3000 && board([](Board &b) { return b.chip.asleep(); }); ++k) IOSleep(2);   // the worker has to hear of it
    CHECK(!dozes());
    CHECK(c.command(kOpReadLocalVersion).size() == 9);
    CHECK(turn("baldur_bt_sleep", ways) == 0 && dozes());
  }
  CHECK(c.close() == 0);
  // Nobody has the device open: what goes on by itself is stopped all the same.
  CHECK(baldur_bluetooth_rest(true, &why));
  CHECK(board([](Board &b) { return !b.chip.setsOn; }) == ((ways & 2) != 0));
  CHECK(baldur_bluetooth_rest(false, &why));
  for (unsigned k = 0; k < 400 && !board([](Board &b) { return b.chip.setsOn; }); ++k) usleep(100);
  CHECK(board([](Board &b) { return b.chip.setsOn; }) == (1u << 3 | 1u << 5));
  CHECK(board([](Board &b) { return b.chip.lostAsleep; }) == 0);
  // A chip that never answers the wake-up is taken down, and the next client starts it again.
  if (!(ways & 1)) return;
  CHECK(c.open() == 0 && dozes());
  board([](Board &b) { return b.chip.ctsDead = true, 0; });
  CHECK(c.write({1, 0x01, 0x10, 0}) == 0);
  CHECK(waitLogged("it does not wake up") && board([](Board &b) { return !b.btEn; }));
  (void)c.close();
  board([](Board &b) { return b.chip.ctsDead = false, 0; });
  CHECK(c.open() == 0 && c.command(kOpReadLocalVersion).size() == 9 && c.close() == 0);
}

static void powerFails(unsigned times)
{
  gPowerRc = -5;
  baldur_bluetooth_start();
  while (!gDevice) usleep(100);
  Client c;
  if (times < 3) {
    CHECK(waitLogged("1 failed bring-ups in a row"));
    CHECK(gBoard->safe() && killed().empty());   // no controller, no new daemon
    for (unsigned i = 1; i < times; ++i) CHECK(c.open() == EIO);
    gPowerRc = 0;
    echo(gBoard->chip);
    CHECK(c.open() == 0);
    talk(c, 5, 3);
    CHECK(c.close() == 0 && killed() == std::vector<int>{162});
    return;
  }
  for (unsigned i = 0; i < 6; ++i) {
    const int e = c.open();
    CHECK(e == (i < 2 ? EIO : ENXIO) || e == EIO);
  }
  gPowerRc = 0;   // too late: it stays off, a daemon that opens it every ten seconds cannot keep the chip busy
  const unsigned before = gPowerGets;
  CHECK(c.open() == ENXIO && gPowerGets == before && gBoard->safe() && killed().empty());
  int boot = 0;
  CHECK(sysctl("qbt_boot", &boot) == 0 && boot > 0);
}
static void level3()
{
  gArgs["baldur-bt"] = 3;
  gPowerRc = -5;
  echo(gBoard->chip);
  baldur_bluetooth_start();
  while (!gDevice) usleep(100);
  Client c;
  CHECK(c.open() == 0);
  talk(c, 5, 3);
  CHECK(c.close() == 0 && logged("going on all the same"));
}

// The chip stops taking bytes while a client talks: the client gets an error, the next one a working controller.
static void hangs()
{
  echo(gBoard->chip);
  baldur_bluetooth_start();
  while (!gDevice) usleep(100);
  Client c;
  CHECK(c.open() == 0);
  talk(c, 5, 3);
  board([](Board &b) { return b.chip.ctsDead = true; });
  CHECK(c.command(kOpReadLocalVersion, {}, 5000).empty());
  CHECK(c.packet(100).empty() && c.lastError == EIO && c.write({1, 3, 12, 0}) == EIO);
  CHECK(board([](Board &b) { return b.safe(); }) && logged("taken down"));
  CHECK(c.close() == 0);
  board([](Board &b) { return b.chip.ctsDead = false; });
  c.lastError = 0;
  spawn(900, "bluetoothd");
  CHECK(c.open() == 0);
  talk(c, 20, 4);
  CHECK(c.close() == 0);
  CHECK(killed() == std::vector<int>{162});   // the second start of the controller ends nobody
}
// It takes them and says nothing: seen at the close, the next client gets it started again.
static void silent()
{
  echo(gBoard->chip);
  baldur_bluetooth_start();
  while (!gDevice) usleep(100);
  Client c;
  CHECK(c.open() == 0);
  talk(c, 5, 3);
  CHECK(c.close() == 0);
  CHECK(c.open() == 0);
  board([](Board &b) { return b.chip.deafCommands = 1000; });
  CHECK(c.command(kOpReset, {}, 3000).empty());
  CHECK(c.close() == 0);
  board([](Board &b) { return b.chip.deafCommands = 0; });
  CHECK(c.open() == 0);
  CHECK(logged("answered nothing in this session"));
  talk(c, 20, 4);
  CHECK(c.close() == 0);
}

// A client that leaves with its queue full: the last of the shim's answers got into it in part, and its rest is dropped with the session.
static void halfAnswer()
{
  echo(gBoard->chip);
  baldur_bluetooth_start();
  while (!gDevice) usleep(100);
  Client c;
  for (unsigned round = 0; round < 3; ++round) {
    CHECK(c.open() == 0);
    talk(c, 5, round);
    Bytes many;   // nine bytes each: 32768 of them end inside an answer
    for (unsigned i = 0; i < 4800; ++i) many.insert(many.end(), {1, 0x1b, 0xfd, 0});
    CHECK(c.write(many) == 0);
    int queued = 0;
    for (unsigned i = 0; i < 20000 && queued < int(BALDUR_BT_TTY_FIFO_BYTES); ++i) {
      CHECK(c.ioctl(0x4004667f, &queued) == 0);
      usleep(100);
    }
    CHECK(queued == int(BALDUR_BT_TTY_FIFO_BYTES));
    CHECK(c.close() == 0);
  }
  CHECK(c.open() == 0);
  talk(c, 10, 9);
  CHECK(c.close() == 0);
}
// tcflush in the middle of a stream (a daemon that was started again while advertising reports come in): what follows starts with a packet.
static void flushes()
{
  echo(gBoard->chip);
  baldur_bluetooth_start();
  while (!gDevice) usleep(100);
  Client c;
  CHECK(c.open() == 0);
  unsigned cut = 0;
  for (unsigned i = 0; i < 60; ++i) {
    CHECK(c.command(0x2042, {1, 0, 0, 0, 0, 0}) == Bytes{0});
    for (unsigned k = 0; k < i % 7; ++k) CHECK(c.packet().size() == 43);
    const uint64_t until = fk_now_ns() + 10000 * (i % 23);
    while (fk_now_ns() < until) usleep(1);
    int queued = 0, what = i & 1 ? FREAD : 0;
    CHECK(c.ioctl(0x4004667f, &queued) == 0);
    cut += (size_t(queued) + c.held.size()) % 43 != 0;
    CHECK(c.ioctl(0x80047410, &what) == 0);
    c.held.clear();
    for (Bytes p = c.packet(); !p.empty(); p = c.packet(100)) CHECK(p.size() == 43 && p[1] == 0x3e);
  }
  std::printf("  %u of 60 flushes came inside a packet\n", cut);
  CHECK(cut > 5);
  talk(c, 10, 9);
  CHECK(c.close() == 0);
}

// The daemons that ran before the driver are ended once, when the controller is up, BlueTool first; launchd's new bluetoothd finds it. Others
// with names like theirs are left alone, and so is a pid that belongs to somebody else by then.
static std::atomic<bool> gNewDaemon;
static void restarts()
{
  spawn(1, "launchd");
  spawn(170, "bluetoothd2");
  spawn(171, "bluetoothuserd");
  spawn(172, "bluetooth");
  spawn(300, "BlueTool");
  spawn(310, "BlueTool");
  gAfterWalk = [] {   // 310 ends by itself during the bring-up, and its pid goes to another program
    std::lock_guard<std::mutex> g(gProcLock);
    for (proc_t p : gProcs)
      if (p->pid == 310) strlcpy(p->name, "mdworker", sizeof p->name);
  };
  gLaunchd = [](const struct proc &gone) {
    if (std::strcmp(gone.name, "bluetoothd")) return;
    spawn(500, "bluetoothd");
    gNewDaemon = true;
  };
  echo(gBoard->chip);
  baldur_bluetooth_start();
  while (!gNewDaemon) usleep(100);
  CHECK(logged("BlueTool (pid 300) started before") && logged("bluetoothd (pid 162) started before") && logged("the controller is up"));
  Client c;
  c.process = {500, "bluetoothd", 0};
  CHECK(c.open() == 0);
  talk(c, 10, 2);
  CHECK(c.close() == 0);
  CHECK(killed() == (std::vector<int>{300, 162}) && gProcs.size() == 6);
  CHECK(logged("BlueTool (pid 310): gone already") && logged("bluetoothd (pid 162): ended") && logged("tty: open by bluetoothd (pid 500): controller 0, result 0"));
  gIdleNs = 1000000;
  const uint64_t until = fk_now_ns() + 70000000000ull;
  while (fk_now_ns() < until) usleep(1000);
  CHECK(!logged("nobody has opened"));
}
// The early half: before launchd is there macOS has the address and the serial device, and nothing has touched the hardware. A daemon that
// opens the device waits in the kernel until the controller is up, and none is ended.
static void early()
{
  gProcs.clear();
  gHaveRadioNode = true;
  gSleepUs = 500;
  echo(gBoard->chip);
  baldur_bluetooth_early();
  baldur_bluetooth_early();
  CHECK(waitLogged("neither bluetoothd nor BlueTool runs yet"));
  CHECK(gDevice && gServices.size() == 1 && gChosen.properties["mac-address-bluetooth0"].bytes.size() == 6);
  spawn(169, "bluetoothd");
  std::atomic<int> opened{-1};
  Client c;
  c.process = {169, "bluetoothd", 0};
  std::thread first([&] { opened = c.open(); });
  const unsigned sleeps = gSleeps;
  while (gSleeps < sleeps + 20) usleep(100);
  CHECK(opened == -1 && !gVa[0] && !gPowerGets && gBoard->writes == 0 && gBoard->powerOns == 0 && !gDumps && gThreadCount == 1);
  baldur_bluetooth_start();
  first.join();
  gSleepUs = 0;
  CHECK(opened == 0 && gThreadCount == 1 && gPowerGets == 1);
  talk(c, 10, 6);
  CHECK(c.close() == 0 && killed().empty());
}
// The early half alone: after five minutes the device says that there is no controller.
static void earlyAlone()
{
  gProcs.clear();
  baldur_bluetooth_early();
  CHECK(waitLogged("nobody started the controller in 300 s"));
  int boot = -1;
  while (sysctl("qbt_boot", &boot)) usleep(100);
  CHECK(boot == ENXIO && !gVa[0] && !gPowerGets && gBoard->writes == 0);
}
static void earlyLookOnly()
{
  gArgs["baldur-bt"] = 1;
  baldur_bluetooth_early();
  usleep(20000);
  CHECK(!gThreadCount && gLog.empty());
  lookOnly(false);
}
// One that starts while the controller does has seen the right description and is left alone. Nobody opens the device: the log says so, once.
static void nobodyComes()
{
  gProcs.clear();
  gAfterWalk = [] { spawn(400, "bluetoothd"); };
  baldur_bluetooth_start();
  CHECK(waitLogged("the controller is up"));
  gIdleNs = 1000000;
  const uint64_t t0 = fk_now_ns();
  while (fk_now_ns() < t0 + 50000000000ull) usleep(1000);
  CHECK(!logged("nobody has opened"));
  while (fk_now_ns() < t0 + 200000000000ull) usleep(1000);
  CHECK(logged("neither bluetoothd nor BlueTool runs yet") && logged("nobody has opened /dev/cu.BLTH in the 60 s") && logged("  bluetoothd (pid 400)"));
  unsigned lines = 0;
  for (const std::string &l : gLog) lines += l.find("nobody has opened") != std::string::npos;
  CHECK(lines == 1 && killed().empty());
}

static void raw()
{
  gArgs["baldur-bt-raw"] = 1;
  gStrings.clear();
  gHaveRadioNode = false;
  Bytes seen;
  gBoard->chip.host = [&seen](Chip &c, const Bytes &f) {
    if (f[0] != kH4Command) return false;
    seen = f;
    c.reply(le16(&f[1]), {0x00, 0x77});
    return true;
  };
  baldur_bluetooth_start();
  while (!gDevice || gServices.empty()) usleep(100);
  CHECK(gServices[0]->properties["transport-encoding"].bytes == (Bytes{1, 0, 0, 0}));
  Client c;
  CHECK(c.open() == 0);
  CHECK(c.command(0xfc79, {5}) == (Bytes{0, 0x77}) && seen == (Bytes{1, 0x79, 0xfc, 1, 5}));
  CHECK(c.close() == 0 && logged("MISSING") && !logged("vmm-hide"));
}
// One route by name, another NVM, a tty node that never appears during the start.
static void arguments()
{
  gArgs["baldur-bt-try"] = 3;
  gArgs["baldur-bt-nvm"] = 0;
  gArgs["baldur-bt-delay"] = 2;
  gArgs["icebt_le_fast"] = 0;
  gStrings["vmm-hide"] = "bluetoothd2,BlueTool,akd";
  echo(gBoard->chip);
  baldur_bluetooth_start();
  while (!gDevice) usleep(100);
  Client c;
  CHECK(c.open() == 0);
  CHECK(logged("8 Mbit/s, peripheral side first): the controller is up") && logged("NVM brhbtnv20.bin") && logged("as asked"));
  CHECK(gBoard->ns > 3000000000ull);
  CHECK(logged("Needed: vmm-hide=bluetoothd,BlueTool"));
  // Of an address or a key nothing gets into the log.
  CHECK(c.command(0xfc01, {0xa1, 0xb2, 0xc3, 0xd4, 0xe5, 0xf6}) == (Bytes{0}));
  CHECK(c.command(0xfce2, {0x42, 0, 0, 1, 0x5e, 0x5e}) == (Bytes{1, 0x42, 0, 0, 1}));
  CHECK(c.command(0xfdd0, {0x03, 0x44, 0x5e, 0x5e}) == (Bytes{1, 0x03, 0x44}));
  CHECK(logged("vendor command fc01 (6 bytes): answered here with 00") && logged("vendor command fce2 42 00 00 01 (6 bytes)") &&
        logged("vendor command fdd0 03 44 (4 bytes)") && !logged(" a1") && !logged(" 5e"));
  talk(c, 100, 9);
  // The connection request leaves as it came.
  Bytes create(25, 0), got;
  create[13] = 12, create[15] = 24;
  board([&](Board &b) {
    b.chip.host = [&got](Chip &, const Bytes &f) {
      got = f;
      return true;
    };
    return 0;
  });
  (void)c.command(0x200d, create, 50);
  CHECK(got.size() == 29 && got[17] == 12 && got[19] == 24);
  CHECK(c.close() == 0);
}

int main(int argc, char **argv)
{
  gVerbose = argc > 2;
  struct Scenario {
    const char *name;
    std::function<void()> run;
  };
  const std::vector<Scenario> scenarios = {
    {"level0", level0},
    {"look", [] { lookOnly(false); }},
    {"look-clocked", [] { lookOnly(true); }},
    {"full", [] { full(false, false); }},
    {"full-ibs", [] { full(true, false); }},
    {"full-strict-watermark", [] { gBoard->strictWatermark = true, full(false, false); }},
    {"full-polled", [] { full(false, true); }},
    {"busy", busy},
    {"sleeps", sleeps},
    {"nights", [] { nights(0); }},
    {"nights-chip", [] { nights(1); }},
    {"nights-jobs", [] { nights(2); }},
    {"nights-both", [] { nights(3); }},
    {"power-fails-once", [] { powerFails(1); }},
    {"power-fails-twice", [] { powerFails(2); }},
    {"power-fails", [] { powerFails(3); }},
    {"level3", level3},
    {"hangs", hangs},
    {"silent", silent},
    {"half-answer", halfAnswer},
    {"flushes", flushes},
    {"raw", raw},
    {"arguments", arguments},
    {"restarts", restarts},
    {"early", early},
    {"early-alone", earlyAlone},
    {"early-look", earlyLookOnly},
    {"nobody-comes", nobodyComes},
  };
  int bad = 0;
  for (const Scenario &s : scenarios) {
    if (argc > 1 && std::strcmp(argv[1], "all") && std::strcmp(argv[1], s.name)) continue;
    std::printf("%s\n", s.name);
    std::fflush(stdout);
    const pid_t child = fork();
    if (!child) {
      alarm(120);
      struct sigaction a = {};
      a.sa_sigaction = onFault;
      a.sa_flags = SA_SIGINFO | SA_NODEFER;
      sigaction(SIGBUS, &a, nullptr);
      sigaction(SIGSEGV, &a, nullptr);
      gBoard = new Board;
      gArgs["baldur-bt"] = 2;
      const uint8_t id[8] = {0xd1, 0x7a, 0x55, 0x01, 0x99, 0xc3, 0x20, 0x04};
      gChosen.properties["unique-chip-id"].bytes.assign(id, id + 8);
      gDefaults.properties["vmm-present"].bytes = {1, 0, 0, 0};
      gStrings["vmm-hide"] = "akd,bluetoothd,BlueTool";
      spawn(162, "bluetoothd");   // launchd started it long ago
      s.run();
      checkClean();
      if (failures && !gVerbose) {
        std::lock_guard<std::mutex> g(gLogLock);
        for (size_t i = gLog.size() > 60 ? gLog.size() - 60 : 0; i < gLog.size(); ++i) std::printf("    %s", gLog[i].c_str());
      }
      std::fflush(stdout);
      _exit(failures ? 1 : 0);
    }
    int status = 0;
    waitpid(child, &status, 0);
    if (status) {
      ++bad;
      std::printf("  %s: FAILED (%s %d)\n", s.name, WIFSIGNALED(status) ? "signal" : "exit", WIFSIGNALED(status) ? WTERMSIG(status) : WEXITSTATUS(status));
    }
  }
  std::printf("driver_host: %d scenario(s) failed\n", bad);
  return bad != 0;
}

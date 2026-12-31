/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The build puts this into its copy of NativeAdrenoPublish.cpp, behind the definition of g (scripts/build-baldur-adreno840.py): every take, release and sleep of g.lock below
 * it goes through here. The lock is taken and left as before, by the same call and in the same order; with baldur-gpu-calls=1 the clock is read around it, and the recorder is
 * told once the lock is left (DriverLock.cpp). Without the word it is one load and a branch. Host test: tests/driver_lock.cpp. */
extern "C" {
extern uint32_t baldur_driver_lock_on;      /* goes from 0 to 1 once */
void baldur_driver_lock_told(uint32_t method,uint32_t how,uint64_t slept,uint64_t asked,uint64_t got,uint64_t left);
}
struct BaldurHold {uint64_t slept,asked,got;uint32_t method,how;};
static BaldurHold baldurHold;               /* of the holder, written under the lock only; got 0: not noted */
static uint64_t baldurWoken[16];            /* when somebody ended a sleep on g.lock, the newest 16; under the lock too */
static uint32_t baldurWakes;
static inline bool baldurNoted(IOLock *lock) {return __improbable(__atomic_load_n(&baldur_driver_lock_on,__ATOMIC_ACQUIRE)) && lock==g.lock;}
/* For lockTimed: the clock before its first try, and, where that failed and the lock is held now, the time from which it waited. */
static inline uint64_t baldurLockAsk(void) {return baldurNoted(g.lock)?mach_absolute_time():0;}
static inline void baldurLockAsked(uint64_t asked) {if(asked && baldurNoted(g.lock))baldurHold.asked=asked;}
/* The lock is held: what for. */
static inline void baldurLockMethod(uint64_t method) {if(baldurNoted(g.lock))baldurHold.method=uint32_t(method);}
static void baldurLockLock(IOLock *lock)
{
    if(!baldurNoted(lock)) {IOLockLock(lock);return;}
    const uint64_t asked=mach_absolute_time();
    IOLockLock(lock);
    baldurHold={0,asked,mach_absolute_time(),0,0};
}
static bool baldurLockTryLock(IOLock *lock)
{
    if(!IOLockTryLock(lock))return false;
    if(baldurNoted(lock)) {const uint64_t now=mach_absolute_time();baldurHold={0,now,now,0,0};}
    return true;
}
static void baldurLockUnlock(IOLock *lock)
{
    if(!baldurNoted(lock) || !baldurHold.got) {IOLockUnlock(lock);return;}
    const BaldurHold hold=baldurHold;
    baldurHold.got=0;
    const uint64_t left=mach_absolute_time();
    IOLockUnlock(lock);
    baldur_driver_lock_told(hold.method,hold.how,hold.slept,hold.asked,hold.got,left);
}
static void baldurLockWakeup(IOLock *lock,void *event,bool one)
{
    IOLockWakeup(lock,event,one);           /* the clock after it: before it they still sleep */
    if(baldurNoted(lock) && event==&g.retire_in_flight)baldurWoken[baldurWakes++%16]=mach_absolute_time();
}
/* The sleep gives the lock away and has it again when it returns: one hold ends, the next one begins, for the same call. It asks for the lock from the moment it is woken (the
 * first wake after it fell asleep) or its time is up. All of this file's sleeps on g.lock wait for g.retire_in_flight, and its wakes come from holders of the lock. */
template<typename Sleep> static int baldurLockAsleep(IOLock *lock,uint64_t deadline,Sleep sleep)
{
    if(!baldurNoted(lock) || !baldurHold.got)return sleep();
    const BaldurHold hold=baldurHold;
    baldurHold.got=0;
    const uint64_t left=mach_absolute_time();
    baldur_driver_lock_told(hold.method,hold.how|LockInside,hold.slept,hold.asked,hold.got,left);
    const int result=sleep();
    const uint64_t got=mach_absolute_time();
    uint64_t asked=0;
    for(uint32_t back=1;back<=16;++back) {
        const uint64_t woken=baldurWoken[(baldurWakes-back)%16];
        if(woken<left)break;
        if(woken<=got)asked=back<16?woken:0;
    }
    if(result==THREAD_TIMED_OUT)asked=deadline<left?left:deadline>got?got:deadline;
    baldurHold={asked?asked-left:0,asked?asked:left,got,hold.method,uint32_t(LockSlept|(asked?0:LockUnsure))};
    return result;
}
static int baldurLockSleep(IOLock *lock,void *event,UInt32 type) {return baldurLockAsleep(lock,0,[&] {return int(IOLockSleep(lock,event,type));});}
static int baldurLockSleepDeadline(IOLock *lock,void *event,AbsoluteTime deadline,UInt32 type)
{
    return baldurLockAsleep(lock,deadline,[&] {return int(IOLockSleepDeadline(lock,event,deadline,type));});
}
#undef IOLockLock
#undef IOLockTryLock
#undef IOLockUnlock
#undef IOLockSleep
#undef IOLockSleepDeadline
#undef IOLockWakeup
#define IOLockLock(lock) baldurLockLock(lock)
#define IOLockTryLock(lock) baldurLockTryLock(lock)
#define IOLockUnlock(lock) baldurLockUnlock(lock)
#define IOLockSleep(lock,event,type) baldurLockSleep(lock,event,type)
#define IOLockSleepDeadline(lock,event,deadline,type) baldurLockSleepDeadline(lock,event,deadline,type)
#define IOLockWakeup(lock,event,one) baldurLockWakeup(lock,event,one)

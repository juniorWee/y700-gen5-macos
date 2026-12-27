/* SPDX-License-Identifier: MIT */
/* baldur: the GPU turns every picture of macOS's by a quarter onto the panel's buffer (package/BaldurGopDisplay/PanelTurn.cpp decides when, boot
 * argument baldur-gpu-turn). Included at the end of NativeAdrenoPublish.cpp by scripts/build-baldur-adreno840.py: it needs that file's globals.
 *
 * One submission of the kernel's own per picture, in a GPU address space of its own (NativeAdrenoGpuContext::createVm): a fault or a hang in it makes
 * only that address space unusable and is found by the driver's own hang check. The picture's pages are taken from the surface's own memory
 * descriptor and mapped for reading only; the panel's three buffers are mapped once. Baldur has one ring and no preemption, and every submission
 * begins and ends with an idle wait and cache cleaning, so a submission that is given behind WindowServer's reads a finished picture.
 *
 * All three calls come from the display, one at a time (it holds its own lock). Nothing here waits for the driver's lock longer than kLockUs. */
#include "GpuTurnPackets.h"
extern "C" volatile uint32_t native_adreno_io_coherent;   /* IcelandGpuPower.cpp's probe */

namespace {
struct TurnPages {
    void *key=nullptr;                       /* the surface's descriptor, which backing holds, or null */
    uint64_t physical=0,iova=0,handle=0,bytes=0,used_us=0;
    NativeAdrenoMemory backing;
};
struct TurnState {
    enum : unsigned {Pictures=6,Panels=3,Slots=4,SlotBytes=4096,TimesAt=Slots*SlotBytes,CommandBytes=TimesAt+4096};
    NativeAdrenoProcessVm *space=nullptr;
    NativeAdrenoMemory commands;
    uint64_t commands_handle=0,commands_iova=0;
    TurnPages picture[Pictures],panel[Panels];
    bool dead=false,active=false;            /* active: a submission whose end nobody has seen yet */
    int last=1;                              /* how the last one ended */
    uint32_t fence=0,epoch=0,count=0,slot=0;
    uint64_t given_us=0;
    uint32_t draw_us=0,all_us=0;
};
constinit TurnState gTurnJob;
constexpr uint32_t kTurnLockUs=500,kTurnRetireUs=500;
constexpr uint64_t kTurnQueue=UINT64_C(0xba1d0001)<<32;   /* above every client's range */
constexpr uint64_t kTurnForgetUs=20000000;
/* Fixed places in the address space of our own, all where a client's memory begins (4 GiB) or higher: UCHE takes addresses from 1 MiB on for the
 * GPU's internal memory, and the ring's own buffers are below too. Commands and stamps, then the panel's buffers, then the pictures. */
constexpr uint64_t kTurnStep=UINT64_C(256)<<20,kTurnCommands=GpuClientVaStart,kTurnPanels=kTurnCommands+kTurnStep,
    kTurnPictures=kTurnPanels+TurnState::Panels*kTurnStep;

uint64_t turnNow() {return g.clock.now_us?g.clock.now_us(g.clock.cookie):0;}

/* The physical pages of a descriptor that somebody else made, wired, as NativeAdrenoMemory::importTask takes them over. */
IOReturn turnPages(IOMemoryDescriptor *memory,uint64_t bytes,bool read_only,NativeAdrenoPreparedImport *out)
{
    const uint64_t limit=UINT64_C(1)<<g.output_bits;
    memory->retain();
    IOReturn status=memory->prepare();
    if(status) {memory->release();return status;}
    const size_t most=size_t(bytes/4096);
    NativeAdrenoPhysicalSpan *spans=IONewData(NativeAdrenoPhysicalSpan,most);
    size_t count=0;
    if(!spans)status=kIOReturnNoMemory;
    for(uint64_t at=0;!status && at<bytes;) {
        IOByteCount length=0;
        const addr64_t physical=memory->getPhysicalSegment(at,&length,kIOMemoryMapperNone);
        uint64_t step=length&~UINT64_C(4095);
        if(step>bytes-at)step=bytes-at;
        if(!physical || (physical&4095) || !step || physical>=limit || step>limit-physical || NativeAdrenoPoolContains(physical,step))
            {status=kIOReturnUnsupported;break;}
        if(count && physical==spans[count-1].physical+spans[count-1].bytes)spans[count-1].bytes+=step;
        else spans[count++]={at,physical,step};
        at+=step;
    }
    if(status) {
        if(spans)IODeleteData(spans,NativeAdrenoPhysicalSpan,most);
        (void)memory->complete();memory->release();return status;
    }
    *out=NativeAdrenoPreparedImport{};
    out->descriptor=memory;out->spans=spans;out->bytes=size_t(bytes);out->span_count=count;out->span_capacity=most;
    out->address=4096;out->task=kernel_task;out->bits=g.output_bits;out->read_only=read_only;
    out->owner_uncached=true;     /* the processors' caches are no matter of the submission's: see the shareability below */
    out->attempted=true;out->status=kIOReturnSuccess;
    return kIOReturnSuccess;
}
void turnDiscard(NativeAdrenoPreparedImport *made)
{
    if(!made->held())return;
    IODeleteData(made->spans,NativeAdrenoPhysicalSpan,made->span_capacity);
    (void)made->descriptor->complete();made->descriptor->release();
    *made=NativeAdrenoPreparedImport{};
}
/* Under g.lock. */
IOReturn turnMap(NativeAdrenoVm *vm,TurnPages *to,uint64_t iova,NativeAdrenoPreparedImport *made,void *key,uint64_t physical,unsigned permissions,bool coherent)
{
    const uint64_t bytes=made->bytes;
    if(bytes>kTurnStep)return kIOReturnBadArgument;
    IOReturn status=to->backing.importTask(kernel_task,4096,size_t(bytes),g.output_bits,size_t(bytes),made);
    if(status)return status;
    uint64_t handle=0;
    status=vm->map(&to->backing,0,iova,permissions,coherent?1:0,coherent?3:2,&handle);
    if(status) {(void)to->backing.release();return status;}
    to->key=key;to->physical=physical;to->iova=iova;to->handle=handle;to->bytes=bytes;to->used_us=turnNow();
    return kIOReturnSuccess;
}
IOReturn turnUnmap(NativeAdrenoVm *vm,TurnPages *p)
{
    if(!p->handle)return kIOReturnSuccess;
    IOReturn status=vm->unmap(p->handle);
    if(status)return status;               /* busy: a submission that has not been retired still reads it */
    status=p->backing.release();
    p->handle=0;p->key=nullptr;p->physical=0;p->bytes=0;
    return status;
}
/* Under g.lock: the address space and the memory for the commands, once. */
IOReturn turnPrepare()
{
    TurnState &t=gTurnJob;
    if(t.commands_handle)return kIOReturnSuccess;
    if(!g.context || g.submit->tableMode()!=2 || g.submit->preemption())return kIOReturnUnsupported;
    IOReturn status=t.space?kIOReturnSuccess:g.context->createVm(&t.space);
    if(!status && !t.space->vm())status=kIOReturnNotReady;
    if(!status && !t.commands.backed())status=t.commands.allocate(TurnState::CommandBytes,g.output_bits,true,TurnState::CommandBytes);
    t.commands_iova=kTurnCommands;
    if(!status)status=t.space->vm()->map(&t.commands,0,t.commands_iova,ArmSmmu4KRead|ArmSmmu4KWrite,0,2,&t.commands_handle);
    return status;
}
/* A picture the engine cannot read as it lies in memory: the processors turn it. Not an error, but told once: it would be so for every one. */
int turnUnfit(uint64_t bytes,uint64_t offset,uint64_t stride,uint32_t width,uint32_t height,uint64_t panel,uint32_t panel_stride)
{
    static bool told;
    if(!told)IOLog("BALDUR GpuTurn: not for the GPU: %ux%u, %llu bytes, offset %llu, stride %llu, panel %#llx, stride %u\n",width,height,(unsigned long long)bytes,
        (unsigned long long)offset,(unsigned long long)stride,(unsigned long long)panel,panel_stride);
    told=true;
    return 1;
}
int turnOff(const char *what,IOReturn status)
{
    if(!gTurnJob.dead)IOLog("BALDUR GpuTurn: %s failed (%#x), off\n",what,unsigned(status));
    gTurnJob.dead=true;
    return -1;
}
/* What happened to the last submission: 1 done (or none given), 0 not yet, -1 lost. Takes no lock. */
int turnState()
{
    TurnState &t=gTurnJob;
    if(!t.active)return t.last;
    uint32_t done[2]={0,0},epoch=0;
    const bool known=g.submit->hwRingDoneLockFree(done,&epoch);
    if(known && epoch==t.epoch && int32_t(done[0]-t.fence)<0)return 0;
    t.active=false;t.last=known && epoch==t.epoch?1:-1;
    if(t.last<0) {t.dead=true;return -1;}
    t.all_us=uint32_t(turnNow()-t.given_us);
    /* The GPU's clock before and after, 19.2 MHz. The processor has only ever read these lines. */
    volatile uint64_t *times=reinterpret_cast<volatile uint64_t *>(static_cast<uint8_t *>(t.commands.mapping())+TurnState::TimesAt)+t.slot*8;
    (void)NativeAdrenoMaintainOwnedPages(static_cast<uint8_t *>(t.commands.mapping())+TurnState::TimesAt,4096,NativeAdrenoInvalidate);
    const uint64_t from=times[0],to=times[1];
    t.draw_us=to>from && to-from<UINT64_C(19200000)?uint32_t((to-from)*10/192):0;
    return 1;
}
}

/* 0: given to the GPU. 1: not now. -1: never again. panel_offset: bytes, where in every line of the panel the picture begins; height is then less
 * than a line holds (PanelLift.h: a part of a picture beside something else). flags: 1, the GPU looks into the processors' caches when it
 * reads the picture. Not the default: the picture was written by the GPU, so memory has it, while the caches may still hold the lines of an older
 * picture from the last time the processors turned one out of the same surface. */
extern "C" int baldur_gputurn_submit(void *surface,uint64_t offset,uint64_t stride,uint32_t width,uint32_t height,uint32_t turn,uint64_t panel,
    uint32_t panel_stride,uint32_t panel_offset,uint32_t flags)
{
    TurnState &t=gTurnJob;
    if(t.dead)return -1;
    if(!__atomic_load_n(&g.published,__ATOMIC_ACQUIRE) || !g.submit || !g.lock || !g.clock.now_us)return 1;
    if(turnState()==0)return 1;
    IOMemoryDescriptor *memory=surface?OSDynamicCast(IOMemoryDescriptor,static_cast<OSObject *>(surface)):nullptr;
    const uint64_t picture_bytes=memory?memory->getLength():0;
    const uint64_t panel_bytes=(uint64_t(panel_stride)*width+4095)&~UINT64_C(4095);
    if(!memory || !picture_bytes || (picture_bytes&4095) || (panel&4095) || ((offset|panel_offset)&63) || stride>UINT32_MAX || !height ||
        panel_offset>panel_stride || (panel_stride-panel_offset)/4<height ||
        offset>picture_bytes || (picture_bytes-offset)/height<stride || picture_bytes>kTurnStep || panel_bytes>kTurnStep ||
        !baldur_gputurn::usable({UINT64_C(1)<<32,UINT64_C(1)<<32,uint32_t(stride),panel_stride,width,height,turn,UINT64_C(1)<<32}))
        return turnUnfit(picture_bytes,offset,stride,width,height,panel,panel_stride);
    const uint64_t now=turnNow();
    TurnPages *from=nullptr,*to=nullptr,*free_picture=nullptr,*free_panel=nullptr;
    for(TurnPages &p:t.picture) {
        if(p.handle && p.key==memory && p.bytes==picture_bytes)from=&p;
        else if(!p.handle) {if(!free_picture || free_picture->handle)free_picture=&p;}
        else if(!free_picture || (free_picture->handle && p.used_us<free_picture->used_us))free_picture=&p;
    }
    for(TurnPages &p:t.panel) {
        if(p.handle && p.physical==panel && p.bytes==panel_bytes)to=&p;
        else if(!p.handle && !free_panel)free_panel=&p;
    }
    if(!to && !free_panel)return turnOff("a fourth panel buffer",kIOReturnNoResources);
    /* Wiring and looking up the pages takes a while, so it is done before the driver's lock is taken. */
    NativeAdrenoPreparedImport new_picture{},new_panel{};
    IOReturn status=kIOReturnSuccess;
    if(!from && (status=turnPages(memory,picture_bytes,true,&new_picture)))return turnOff("taking the picture's pages",status);
    if(!to) {
        IOMemoryDescriptor *d=IOMemoryDescriptor::withPhysicalAddress(IOPhysicalAddress(panel),IOByteCount(panel_bytes),kIODirectionInOut);
        status=d?turnPages(d,panel_bytes,false,&new_panel):kIOReturnNoMemory;
        if(d)d->release();
        if(status) {turnDiscard(&new_picture);return turnOff("taking the panel's pages",status);}
    }
    bool locked=IOLockTryLock(g.lock);
    for(uint32_t waited=0;!locked && waited<kTurnLockUs;waited+=10) {IODelay(10);locked=IOLockTryLock(g.lock);}
    if(!locked) {turnDiscard(&new_picture);turnDiscard(&new_panel);return 1;}
    const char *what="preparing";
    bool later=false;
    if(g.retire_in_flight) {
        uint64_t deadline=0;
        clock_interval_to_deadline(kTurnRetireUs,NSEC_PER_USEC,&deadline);
        later=!waitRetireIdleLockedDeadline(deadline);
    }
    const bool coherent=native_adreno_io_coherent && (flags&1);
    uint32_t fence=0;
    if(!later)status=turnPrepare();
    NativeAdrenoVm *const vm=!later && !status?t.space->vm():nullptr;
    if(vm) {
        if(!to) {
            what="mapping the panel";
            status=turnMap(vm,free_panel,kTurnPanels+uint64_t(free_panel-t.panel)*kTurnStep,&new_panel,nullptr,panel,ArmSmmu4KRead|ArmSmmu4KWrite,false);
            if(!status)to=free_panel;
        }
        if(!status && !from) {
            what="mapping the picture";
            status=turnUnmap(vm,free_picture);
            if(status==kIOReturnBusy) {later=true;status=kIOReturnSuccess;}
            else if(!status)status=turnMap(vm,free_picture,kTurnPictures+uint64_t(free_picture-t.picture)*kTurnStep,&new_picture,memory,0,ArmSmmu4KRead,coherent);
            if(!status && !later)from=free_picture;
        }
    }
    if(vm && !status && !later) {
        /* At most one surface that has gone is given up per picture, and only when others are in use. */
        for(TurnPages &p:t.picture)
            if(p.handle && &p!=from && now>p.used_us && now-p.used_us>kTurnForgetUs) {(void)turnUnmap(vm,&p);break;}
        t.slot=(t.slot+1)%TurnState::Slots;
        uint32_t *const words=reinterpret_cast<uint32_t *>(static_cast<uint8_t *>(t.commands.mapping())+t.slot*TurnState::SlotBytes);
        static_assert(baldur_gputurn::kWords*4<=TurnState::SlotBytes,"the commands fit");
        const uint32_t count=baldur_gputurn::build({from->iova+offset,to->iova+panel_offset,uint32_t(stride),panel_stride,width,height,turn,
            t.commands_iova+TurnState::TimesAt+t.slot*64},words);
        if(!count)later=true;                /* usable() has said yes above */
        else {
            what="giving it to the GPU";
            const NativeAdrenoSubmitBuffer buffer={t.commands_handle,t.commands_iova+t.slot*TurnState::SlotBytes,count*4};
            const NativeAdrenoSubmitImport imports[2]={{from->handle,1},{to->handle,2}};
            t.epoch=g.submit->recoveryEpoch();
            g.submit->nextOwner(0);g.submit->nextPriority(0);
            status=g.submit->submit(vm,&buffer,1,kTurnQueue,&fence,&g.clock,true,imports,2,nullptr);
            g.submit->nextPriority(-1);
            if(status==kIOReturnBusy) {later=true;status=kIOReturnSuccess;}
            else if(!status) {
                from->used_us=now;
                t.fence=fence;t.given_us=turnNow();t.draw_us=t.all_us=0;t.active=true;++t.count;
                publishSharedStatus();
            }
        }
    }
    IOLockUnlock(g.lock);
    turnDiscard(&new_picture);turnDiscard(&new_panel);
    if(status)return turnOff(what,status);
    if(!later && t.count==1)IOLog("BALDUR GpuTurn: first picture given to the GPU, %ux%u by %u, picture at %#llx (%u parts, %s), panel %#llx, fence %u\n",width,height,turn,
        (unsigned long long)from->iova,unsigned(from->backing.spanCount()),coherent?"caches asked":"caches not asked",(unsigned long long)panel,fence);
    return later?1:0;
}

extern "C" int baldur_gputurn_state(uint32_t *draw_us,uint32_t *all_us)
{
    const int state=turnState();
    if(draw_us)*draw_us=gTurnJob.draw_us;
    if(all_us)*all_us=gTurnJob.all_us;
    return state;
}

/* Sleeps until the picture is done, at most that long. Woken by the GPU's interrupt like every other waiter of the driver. */
extern "C" int baldur_gputurn_wait(uint32_t us)
{
    int state=turnState();
    if(state || !us)return state;
    const uint64_t began=turnNow();
    if(!g.wake_lock) {
        while(!(state=turnState()) && turnNow()-began<us)IODelay(20);
        return state;
    }
    FenceWaiter self{gTurnJob.fence,false,nullptr,nullptr};
    const bool woken=g.interrupts && g.wake_by_interrupt;
    IOLockLock(g.wake_lock);
    self.next=g.waiters;if(g.waiters)g.waiters->prev=&self;g.waiters=&self;
    for(;;) {
        self.armed=true;                     /* before the look: an end between the look and the sleep disarms it */
        IOLockUnlock(g.wake_lock);
        state=turnState();
        const uint64_t gone=turnNow()-began;
        IOLockLock(g.wake_lock);
        if(state || gone>=us)break;
        const uint32_t left=uint32_t(us-gone),pause=woken?(left<1000?left:1000):50;   /* a lost interrupt costs a millisecond */
        uint64_t deadline=0;
        clock_interval_to_deadline(pause,NSEC_PER_USEC,&deadline);
        if(self.armed)(void)IOLockSleepDeadline(g.wake_lock,&self,deadline,THREAD_UNINT);
    }
    if(self.prev)self.prev->next=self.next;else g.waiters=self.next;
    if(self.next)self.next->prev=self.prev;
    IOLockUnlock(g.wake_lock);
    return state;
}

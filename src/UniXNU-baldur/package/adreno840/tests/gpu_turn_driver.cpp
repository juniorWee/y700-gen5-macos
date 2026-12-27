// SPDX-License-Identifier: MIT
// BaldurGpuTurn.inc over the driver's own address spaces, imports, ring and submissions, with upstream's software SMMU and command processor
// (drivers/Adreno740/tests/test_submit.cpp, whose scaffolding is taken over here). Built and run by work/drivers/scanout/tools/gpu-driver-test.py.
#include "XnuMemoryFixture.h"
#include <cstdarg>
#include <string>
#define main upstream_main
#include "test_submit.cpp"
#undef main
#include "NativeAdrenoSmmuMemory.h"
#include "NativeAdrenoPool.h"

// ---- what NativeAdrenoPublish.cpp has around the turn ----
enum {THREAD_UNINT=0,THREAD_TIMED_OUT=1,THREAD_AWAKENED=0,NSEC_PER_USEC=1000};
enum : uint64_t {GpuClientVaStart=0x100000000};
static std::string gLog;
static void testLog(const char *format,...) {char line[400];va_list a;va_start(a,format);vsnprintf(line,sizeof line,format,a);va_end(a);gLog+=line;}
#define IOLog testLog
static bool gContended;
static inline bool IOLockTryLock(IOLock *l) {if(gContended || l->held)return false;l->held=true;return true;}
static void (*gWhileAsleep)();
static int IOLockSleepDeadline(IOLock *l,void *,uint64_t,int)
{CHECK(l->held);l->held=false;clock_us+=200;if(gWhileAsleep)gWhileAsleep();l->held=true;return THREAD_TIMED_OUT;}
static void clock_interval_to_deadline(uint32_t n,uint32_t,uint64_t *out) {*out=n;}
struct NativeAdrenoProcessVm {
    NativeAdrenoTablePages tables;ArmSmmu4KLiveArena arena{};ArmSmmu4KLiveState state{};ArmSmmu4KLiveVisibility visibility{};ArmSmmu4KContextConfig config{};
    NativeAdrenoVm own;
    NativeAdrenoVm *vm() {return &own;}
};
constexpr unsigned kBits=36;
static ArmSmmu4KContextConfig gConfig;

struct NativeAdrenoGpuContext {
    unsigned made=0;IOReturn fail=0;
    IOReturn createVm(NativeAdrenoProcessVm **out)       // NativeAdrenoGpuContext.cpp's, without the ring's own buffers
    {
        *out=nullptr;if(fail)return fail;
        auto *p=new NativeAdrenoProcessVm;
        const uint64_t aperture=UINT64_C(1)<<kBits;
        IOReturn status=NativeAdrenoPrepareSmmuMemory(&p->tables,kBits,40,0,aperture,0,size_t(aperture/4096),&p->arena,&p->state,&p->visibility);
        if(status) {printf("  address space: tables %d\n",status);return status;}
        p->config=gConfig;p->config.lower=&p->arena.config;p->config.lower_tables=&p->state.tables;p->config.asid=16+made;p->config.ttbr0_switched=1;
        p->state.detached=1;p->state.context_offset=CB;
        NativeAdrenoVmRegion lower={&p->tables,&p->arena,&p->state};
        p->own.keepStreamsOnFailure();
        status=p->own.attach(&smmuio,&p->config,&streams,&lower,nullptr,1048576,262144);
        if(status)printf("  address space: attach %d, operation %d\n",status,int(p->own.lastResult().operation));
        if(!status) {++made;*out=p;}
        return status;
    }
};
namespace {
struct FenceWaiter {uint32_t fence;bool armed;FenceWaiter *next,*prev;};
struct Published {
    bool published=false;NativeAdrenoSubmit *submit=nullptr;NativeAdrenoRingClock clock{};IOLock *lock=nullptr;NativeAdrenoGpuContext *context=nullptr;
    uint32_t output_bits=40;IOLock *wake_lock=nullptr;FenceWaiter *waiters=nullptr;bool interrupts=false,wake_by_interrupt=true,retire_in_flight=false;
} g;
bool waitRetireIdleLockedDeadline(uint64_t) {CHECK(g.lock->held);return !g.retire_in_flight;}
void publishSharedStatus() {CHECK(g.lock->held);}
}
#include "BaldurGpuTurn.inc"

static NativeAdrenoGpuContext gContext;
static Path *p;
static void bring()                                       // exposed() with an address space of 36 bits and table switching by the CP
{
    p=new Path;gTurnJob.~TurnState();new (&gTurnJob) TurnState;g=Published{};gContext=NativeAdrenoGpuContext{};gLog.clear();gContended=false;gWhileAsleep=nullptr;
    smmuReset();cp=CpPeer{};clock_us=1000;
    std::memset(ringmem,0xef,sizeof(ringmem));std::memset(fencemem,0,sizeof(fencemem));
    CHECK(!NativeAdrenoPrepareSmmuMemory(&p->tables,kBits,40,0x800000,65536,0,16,&p->arena,&p->state,&p->visibility));
    context=(ArmSmmu4KContextConfig){.lower=&p->arena.config,.lower_tables=&p->state.tables,.id0=mmio[0x20/4],.id2=mmio[0x28/4],.asid=1,.coherent_walk=1,
        .stall_on_fault=0,.continue_after_fault=1};
    context.ttbr0_switched=1;
    ArmSmmu4KContextConfig actual=context;
    CHECK(ArmSmmu4KEncodeContext(&actual,&context_image)==ArmSmmu4KSuccess);
    mmio[0x1008/4]=context_image.cbar;mmio[0x1808/4]=context_image.cba2r;
    mmio[CB/4]=context_image.sctlr;mmio[(CB+0x10)/4]=context_image.tcr2;mmio[(CB+0x30)/4]=context_image.tcr;
    std::memcpy(mmio+(CB+0x20)/4,&context_image.ttbr0,8);std::memcpy(mmio+(CB+0x28)/4,&context_image.ttbr1,8);
    mmio[(CB+0x38)/4]=context_image.mair0;
    CHECK(!ArmSmmu4KAttachStreams(&smmuio,&streams,routes,2,2,&context,&route_result));
    NativeAdrenoVmRegion lower={&p->tables,&p->arena,&p->state};
    CHECK(!p->vm.attach(&smmuio,&context,&streams,&lower,nullptr,32,1000));
    CHECK(!p->ring.attach(&ringio,&ringcache,ringmem,sizeof(ringmem),0x100000,fencemem,sizeof(fencemem),0x108000) && !p->submit.attach(&p->vm,&p->ring));
    CHECK(!p->submit.setTableSwitching(2,[](void *,uint64_t){return IOReturn(kIOReturnSuccess);},nullptr));
    gConfig=context;
    g.submit=&p->submit;g.clock=ringclock;g.lock=IOLockAlloc();g.wake_lock=IOLockAlloc();g.context=&gContext;g.published=true;
}
constexpr uint64_t kPicture=23166976;                      // of an IOSurface: 3040 x 1904 x 4 in whole 16 KiB pages
static IOMemoryDescriptor *surface(uint64_t bytes=kPicture)
{auto *d=new IOMemoryDescriptor;d->bytes=bytes;d->physical_base=fixture.next_physical;fixture.next_physical+=2*bytes+0x10000;++fixture.imports_live;return d;}
static int give(void *s,unsigned panel=0,uint32_t flags=0,uint64_t offset=0,uint64_t stride=12160)
{static const uint64_t panels[3]={0xfc800000,0xba000000,0xbc000000};return baldur_gputurn_submit(s,offset,stride,3040,1904,90,panels[panel],7616,0,flags);}
static void complete() {fencemem[1]=gTurnJob.fence;cp.regs[0x0806]=p->ring.writePointer();}       // the command processor has read all and written the fence
static uint32_t translated(NativeAdrenoVm *vm,uint64_t iova,uint64_t out[5]) {return vm->occupant(iova,out);}

int main()
{
    uint32_t draw=0,all=0;
    {
        bring();
        IOMemoryDescriptor *s[3]={surface(),surface(),surface()};
        CHECK(baldur_gputurn_state(&draw,&all)==1 && baldur_gputurn_wait(1000)==1);
        const int first=give(s[0]);
        printf("  %s",gLog.c_str());
        if(first && gTurnJob.space)printf("  poisoned %d, last operation %d, commands %d\n",gTurnJob.space->vm()->poisoned(),int(gTurnJob.space->vm()->lastResult().operation),gTurnJob.commands.backed());
        CHECK(first==0);
        CHECK(gTurnJob.fence && g.submit->outstanding()==1 && baldur_gputurn_state(&draw,&all)==0 && give(s[1])==1 && g.submit->outstanding()==1);
        uint64_t at[5];
        NativeAdrenoVm *vm=gTurnJob.space->vm();
        CHECK(translated(vm,0x100000000,at) && at[1]==TurnState::CommandBytes && translated(vm,0x110000000,at) && at[1]==0x1615000 && translated(vm,0x140000000,at) && at[1]==kPicture);
        // The words in memory are those of GpuTurnPackets.h at these addresses.
        uint32_t want[baldur_gputurn::kWords];
        const uint32_t n=baldur_gputurn::build({0x140000000,0x110000000,12160,7616,3040,1904,90,uint64_t(0x100000000)+TurnState::TimesAt+gTurnJob.slot*64},want);
        CHECK(n && !std::memcmp(static_cast<uint8_t *>(gTurnJob.commands.mapping())+gTurnJob.slot*4096,want,n*4));
        // The ring is told to run them, on the turn's own table.
        bool found=false;
        const uint32_t ib=uint32_t(gTurnJob.commands_iova+gTurnJob.slot*4096);
        for(unsigned i=0;i+3<8192;++i)found=found || (ringmem[i]==ib && ringmem[i+1]==1 && (ringmem[i+2]&0xfffff)==n);
        CHECK(found && p->ring.table()==vm->ttbr0());
        // Asked while it is drawn, asleep until it is done.
        gWhileAsleep=[] {static int naps;if(++naps==3)complete();};
        auto *times=reinterpret_cast<uint64_t *>(static_cast<uint8_t *>(gTurnJob.commands.mapping())+TurnState::TimesAt)+gTurnJob.slot*8;
        times[0]=1000;times[1]=1000+192*60;
        CHECK(baldur_gputurn_wait(12000)==1 && !g.waiters && baldur_gputurn_state(&draw,&all)==1 && draw==600 && all>=600);
        gWhileAsleep=nullptr;
        // 100 pictures: three surfaces, three buffers. Everything is mapped once.
        const unsigned segments=fixture.segment_calls;
        for(int i=0;i<100;++i) {const int r=give(s[i%3],unsigned(i)%3);if(r)printf("  picture %d: %d %s\n",i,r,gLog.c_str());CHECK(!r);complete();CHECK(baldur_gputurn_state(nullptr,nullptr)==1);}
        CHECK(fixture.segment_calls-segments<20000 && gTurnJob.count==101);
        const unsigned after=fixture.segment_calls;
        for(int i=0;i<100;++i) {const int r=give(s[i%3],unsigned(i)%3);if(r)printf("  picture %d: %d, %zu outstanding, %s\n",i,r,g.submit->outstanding(),gLog.c_str());CHECK(!r);complete();}
        CHECK(fixture.segment_calls==after && g.submit->outstanding()<=2);
        // Surfaces come and go: never more than six are kept, and the ones given up are let go of.
        for(int i=0;i<40;++i) {
            IOMemoryDescriptor *one=surface();
            clock_us+=6000;
            CHECK(give(one,unsigned(i)%3)>=0);complete();CHECK(baldur_gputurn_state(nullptr,nullptr)==1);
            one->release();
            CHECK(fixture.imports_live<=3+6+3);
        }
        CHECK(!gTurnJob.dead);
        // Not used for long: one is given up with every picture.
        clock_us+=30000000;
        for(int i=0;i<12;++i) {CHECK(give(s[0])==0);complete();CHECK(baldur_gputurn_state(nullptr,nullptr)==1);}
        unsigned held=0;
        for(auto &x:gTurnJob.picture)held+=x.handle!=0;
        CHECK(held==1);
        puts("ok  a picture's way through the driver, 240 more, surfaces that come and go");

        // Not now.
        gContended=true;CHECK(give(s[0])==1);gContended=false;
        g.retire_in_flight=true;CHECK(give(s[0])==1);g.retire_in_flight=false;
        const unsigned live=fixture.imports_live;
        gContended=true;CHECK(give(s[1])==1 && fixture.imports_live==live && s[1]->retains==1 && !s[1]->wired);gContended=false;
        CHECK(give(s[0],0,0,32)==1 && give(s[0],0,0,0,12162)==1 && give(s[0],0,0,uint64_t(1)<<40)==1 && give(nullptr)==1);
        IOMemoryDescriptor *odd=surface(kPicture-4096*8);CHECK(give(odd)==1);
        CHECK(!gTurnJob.dead && give(s[0])==0);
        // Not finished in time, then finished.
        CHECK(baldur_gputurn_wait(2000)==0 && !g.waiters && give(s[1])==1);
        complete();CHECK(baldur_gputurn_wait(2000)==1 && give(s[1])==0);complete();CHECK(baldur_gputurn_state(nullptr,nullptr)==1);
        // A part of the picture beside something else: 800 rows cut off above, 800 left free in front of it (PanelLift.h, turned by 270).
        const auto part=[&](uint32_t skip,uint32_t rows,uint32_t from) {return baldur_gputurn_submit(s[0],uint64_t(skip)*12160,12160,3040,rows,270,0xba000000,7616,from,0);};
        CHECK(part(800,1104,3200)==0);
        uint64_t picture=0,panel=0;
        for(auto &x:gTurnJob.picture)if(x.key==s[0])picture=x.iova;
        for(auto &x:gTurnJob.panel)if(x.physical==0xba000000)panel=x.iova;
        const uint32_t m=baldur_gputurn::build({picture+800*12160,panel+3200,12160,7616,3040,1104,270,uint64_t(0x100000000)+TurnState::TimesAt+gTurnJob.slot*64},want);
        CHECK(picture && panel && m && !std::memcmp(static_cast<uint8_t *>(gTurnJob.commands.mapping())+gTurnJob.slot*4096,want,m*4));
        complete();CHECK(baldur_gputurn_state(nullptr,nullptr)==1);
        CHECK(part(800,1120,3200)==1 && part(800,1104,3216)==1 && part(800,1104,7680)==1 && part(816,1104,3200)==1);
        CHECK(!gTurnJob.dead && part(800,1104,0)==0);complete();CHECK(baldur_gputurn_state(nullptr,nullptr)==1);
        puts("ok  a busy driver, layouts the engine cannot read, a picture that is late");
        CHECK(baldur_gputurn_submit(s[0],0,12160,3040,1904,90,0xbe000000,7616,0,0)==-1 && give(s[0])==-1);
    }
    {   // Taken away: the driver has gone, or restarted the GPU.
        bring();
        IOMemoryDescriptor *s=surface();
        CHECK(give(s)==0);
        g.submit=new NativeAdrenoSubmit;                   // not attached: its ring says nothing any more
        CHECK(baldur_gputurn_wait(100)==-1 && baldur_gputurn_state(nullptr,nullptr)==-1 && give(s)==-1);
        bring();
        g.published=false;CHECK(give(s)==1);g.published=true;
        gContext.fail=kIOReturnNoResources;CHECK(give(s)==-1 && s->retains==2);   // the first scenario's import is still held
        CHECK(gLog.find("preparing failed")!=std::string::npos);
        bring();
        fixture.prepare_fail=true;CHECK(give(s)==-1);fixture.prepare_fail=false;
        bring();
        CHECK(!g.submit->setTableSwitching(1,[](void *,uint64_t){return IOReturn(kIOReturnSuccess);},nullptr) && give(s)==-1);
        bring();
        native_adreno_io_coherent=1;
        CHECK(give(s,1,1)==0 && gLog.find("caches asked")!=std::string::npos);
        native_adreno_io_coherent=0;
        puts("ok  a driver that is gone, not ready or out of memory");
    }
    puts("ok");
}

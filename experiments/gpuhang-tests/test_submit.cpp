// SPDX-License-Identifier: BSD-2-Clause-Patent
// The real submit object (with the build script's edits), the real A840 ring code and the real page tables over software registers, once with
// today's rule (argument 0) and once with baldur-gpuhang-mode=2 (argument 2). The peers follow upstream's tests/test_submit.cpp (MIT).
#include "XnuMemoryFixture.h"
#include "HostLog.h"
#include "NativeAdrenoSubmit.h"
#include "BaldurGpuHang.h"
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#define CHECK(x) do {if(!(x)){std::fprintf(stderr,"test_submit mode %u line %d: %s\n",gMode,__LINE__,#x);std::exit(1);}}while(0)
static unsigned gMode,gLong;    /* argument 2: baldur-gpuhang-long, 0: absent */
static std::string gLog;
extern "C" {bool baldur_gpu_hang_ask(uint64_t now_us);bool baldur_gpu_hang_patient(void);unsigned baldur_gpu_hang_tries(void);}
extern "C" void IOLog(const char *format,...)
{char line[512];va_list a;va_start(a,format);std::vsnprintf(line,sizeof line,format,a);va_end(a);gLog+=line;}
extern "C" boolean_t PE_parse_boot_argn(const char *name,void *out,int len)
{
    if(gMode && !std::strcmp(name,"baldur-gpuhang-mode") && len==4) {std::memcpy(out,&gMode,4);return 1;}
    if(gLong && !std::strcmp(name,"baldur-gpuhang-long") && len==4) {std::memcpy(out,&gLong,4);return 1;}
    return 0;
}
IOReturn NativeAdrenoQueryCpuPages(NativeAdrenoCpuState *out) {*out={};return kIOReturnSuccess;}
IOReturn NativeAdrenoMaintainOwnedPages(void *,size_t,NativeAdrenoCacheOperation) {return kIOReturnSuccess;}
void NativeAdrenoNotePhase(unsigned,size_t) {}

enum {SmmuBytes=0x40000,Bank=0x22000};
/* One program: its own address space over its own register peer. */
struct Program {
    uint32_t mmio[SmmuBytes/4]{};
    NativeAdrenoTablePages tables;
    NativeAdrenoMemory object;
    ArmSmmu4KLiveArena arena;
    ArmSmmu4KLiveState state{};
    ArmSmmu4KLiveVisibility visibility;
    ArmSmmu4KIo io{};
    ArmSmmu4KStreamState streams{};
    ArmSmmu4KStream routes[2]={{2,0},{4,1}};
    ArmSmmu4KStreamResult route{};
    ArmSmmu4KContextConfig context{};
    NativeAdrenoVm vm;
    uint64_t handle=0;
    static int r32(void *c,size_t at,uint32_t *v) {*v=static_cast<Program *>(c)->mmio[at/4];return 0;}
    static int r64(void *c,size_t at,uint64_t *v) {std::memcpy(v,static_cast<Program *>(c)->mmio+at/4,8);return 0;}
    static int w32(void *c,size_t at,uint32_t v) {static_cast<Program *>(c)->mmio[at/4]=v;return 0;}
    static int w64(void *c,size_t at,uint64_t v) {std::memcpy(static_cast<Program *>(c)->mmio+at/4,&v,8);return 0;}
    static int bar(void *) {return 0;}
    void open()
    {
        io=(ArmSmmu4KIo){this,SmmuBytes,r32,r64,w32,w64,bar};
        mmio[0x20/4]=(1u<<30)|(1u<<27)|(4u<<9)|8;mmio[0x24/4]=0x40000010;mmio[0x28/4]=0x1433;mmio[0]=0x436;
        for(unsigned i=0;i<8;++i)mmio[(0xc00+4*i)/4]=0x20000;
        mmio[0x800/4]=1u<<31|9;mmio[0xc00/4]=3;
        CHECK(!NativeAdrenoPrepareSmmuMemory(&tables,32,40,0x800000,65536,0,16,&arena,&state,&visibility));
        context=(ArmSmmu4KContextConfig){.lower=&arena.config,.lower_tables=&state.tables,.id0=mmio[0x20/4],.id2=mmio[0x28/4],.asid=1,
            .coherent_walk=1,.stall_on_fault=0,.continue_after_fault=1};
        ArmSmmu4KContextConfig actual=context;ArmSmmu4KContextImage image{};
        CHECK(ArmSmmu4KEncodeContext(&actual,&image)==ArmSmmu4KSuccess);
        mmio[0x1008/4]=image.cbar;mmio[0x1808/4]=image.cba2r;
        mmio[Bank/4]=image.sctlr;mmio[(Bank+0x10)/4]=image.tcr2;mmio[(Bank+0x30)/4]=image.tcr;
        std::memcpy(mmio+(Bank+0x20)/4,&image.ttbr0,8);std::memcpy(mmio+(Bank+0x28)/4,&image.ttbr1,8);mmio[(Bank+0x38)/4]=image.mair0;
        CHECK(!ArmSmmu4KAttachStreams(&io,&streams,routes,2,2,&context,&route));
        NativeAdrenoVmRegion lower={&tables,&arena,&state};
        CHECK(!vm.attach(&io,&context,&streams,&lower,nullptr,32,1000));
        CHECK(!object.allocate(8192,40,false,8192) && !vm.map(&object,0,0x800000,3,0,2,&handle));
    }
};
static uint32_t ringmem[8192],fencemem[1024];
static std::vector<uint32_t> regs(0x10000,0);
static uint64_t gNow=1000000;
static unsigned gBusStops;
static int cwrite(void *,uint32_t reg,uint32_t v) {if(reg==0x3c45 && v)++gBusStops;regs[reg]=v;if(reg==0x3c45)regs[0x3c46]=v;return 0;}
static int cread(void *,uint32_t reg,uint32_t *v) {*v=regs[reg];return 0;}
static int cbarrier(void *) {return 0;}
static int cpublish(void *,const volatile uint32_t *,size_t) {return 0;}
static int cacquire(void *,volatile uint32_t *,size_t) {return 0;}
static uint64_t cnow(void *) {return gNow;}
static int cidle(void *) {gNow+=1000;return 0;}
static NativeAdrenoRingIo ringio{nullptr,cwrite,cread,cbarrier,nullptr,nullptr};
static NativeAdrenoRingCache ringcache{nullptr,cpublish,cacquire};
static NativeAdrenoRingClock ringclock{nullptr,cnow,cidle};
static const uint32_t kWorking=1u<<22|1u<<23|1u<<2,kCpOnly=1u<<23|1u<<2;

struct Lab {
    Program kernel,shop,film,server;   /* the kernel's own address space, two programs and WindowServer */
    NativeAdrenoRing ring;
    NativeAdrenoSubmit submit;
    void open()
    {
        std::memset(ringmem,0xef,sizeof ringmem);std::memset(fencemem,0,sizeof fencemem);std::fill(regs.begin(),regs.end(),0);
        for(Program *p:{&kernel,&shop,&film,&server})p->open();
        CHECK(!ring.attach(&ringio,&ringcache,ringmem,sizeof ringmem,0x100000,fencemem,sizeof fencemem,0x108000));
        CHECK(!submit.attach(&kernel.vm,&ring));
        CHECK(!submit.setTableSwitching(2,[](void *,uint64_t)->IOReturn {return 0;},nullptr));
    }
    /* Each job has a length of its own, by which the ring words show whether it was given to the GPU again. */
    uint32_t give(Program &p,uint32_t dwords)
    {
        NativeAdrenoSubmitBuffer buffer{p.handle,0x800000,dwords*4};uint32_t fence=0;
        submit.nextIsCompositor(&p==&server);
        CHECK(!submit.submit(&p.vm,&buffer,1,0,&fence,&ringclock));
        return fence;
    }
    bool look() {bool hung=true;gNow+=500000;CHECK(!submit.hangCheck(&hung));return hung;}
    int looksUntilHung(int most) {for(int i=1;i<=most;++i)if(look())return i;return 0;}
};
static bool inRing(uint32_t dwords)
{
    for(size_t i=0;i+3<8192;++i)
        if((ringmem[i]>>28)==7 && ((ringmem[i]>>16)&0x7f)==0x3f && ringmem[i+1]==0x800000 && !ringmem[i+2] && (ringmem[i+3]&0xfffff)==dwords)return true;
    return false;
}
static IOReturn restart(void *,NativeAdrenoRing *ring,uint32_t completed)
{std::memset(ringmem,0,sizeof ringmem);return ring->restart(completed);}
static bool logged(const char *text) {return gLog.find(text)!=std::string::npos;}

int main(int argc,char **argv)
{
    gMode=argc>1?unsigned(std::atoi(argv[1])):0;
    gLong=argc>2?unsigned(std::atoi(argv[2])):0;
    const bool busy=gMode==2;
    const unsigned cap=gLong>=1 && gLong<=600?gLong:30;                /* seconds a working job may take: the word, else 30 */
    CHECK(baldur_gpu_hang_tries()==(busy?cap*2+4:1));                 /* a program that ends waits that long and 2 s more, half a second at a time */
    if(busy)CHECK(logged("rule 2: ") && logged((std::to_string(cap)+" s while the GPU works").c_str()));
    {   /* 8 s of one dispatch: the command processor stands at the same words, the shaders work. */
        Lab lab;lab.open();
        regs[0x12]=kWorking;
        CHECK(!lab.look());                 /* nothing was ever submitted */
        const uint32_t fence=lab.give(lab.shop,16);
        const int hung=lab.looksUntilHung(16);
        const bool lives=busy && cap>8;                                   /* with a cap of 8 s or less the dispatch is the hang: at the look the cap falls on */
        if(lives)CHECK(hung==0);else if(busy)CHECK(hung==int(cap*2+1) && logged("it has worked too long"));else CHECK(hung==1 || hung==2);
        if(lives) {
            fencemem[1]=fence;regs[0x12]=0;
            CHECK(!lab.look() && logged("finished after more than") && logged("16 of 16 looks saw it work"));
            CHECK(!lab.submit.wait(fence,&ringclock,1000));
            gNow+=3600000000ull;            /* an hour of rest */
            regs[0x12]=kCpOnly;lab.give(lab.shop,17);
            CHECK(!lab.look() && !baldur_gpu_hang_ask(gNow));
        }
    }
    {   /* The words of a job that moves on through many passes: today's rule gives up at the fourth look, the new one after the cap (30 s, or the word's). */
        Lab lab;lab.open();
        regs[0x12]=kWorking;lab.give(lab.shop,16);
        int hung=0;
        for(int i=1;i<=1300 && !hung;++i) {regs[0x902]=uint32_t(2000-i);if(lab.look())hung=i;}
        if(busy)CHECK(hung==int(4+cap*2));else CHECK(hung==4);
        if(busy)CHECK(logged("it has worked too long"));
    }
    {   /* The deliberate hang: the command processor waits for a word nobody writes. */
        Lab lab;lab.open();
        regs[0x12]=kCpOnly;lab.give(lab.shop,16);
        regs[0x900]=0x800000;regs[0x902]=3;
        const int hung=lab.looksUntilHung(6);
        std::printf("mode %u: a waiting command processor is caught at look %d\n",gMode,hung);
        CHECK(hung>=1 && hung<=2);
        if(busy)CHECK(logged("nothing works any more"));
    }
    {   /* Waits that time out while a dispatch works, and while the GPU stands. */
        Lab lab;lab.open();
        regs[0x12]=kWorking;gBusStops=0;
        const uint32_t fence=lab.give(lab.shop,16);
        for(int i=0;i<10;++i) {gNow+=100000;CHECK(lab.submit.wait(fence,&ringclock,1000)==kIOReturnTimeout);}
        CHECK((gBusStops==0)==busy);
        regs[0x12]=kCpOnly;gBusStops=0;
        for(int i=0;i<10;++i) {gNow+=100000;CHECK(lab.submit.wait(fence,&ringclock,1000)==kIOReturnTimeout);}
        CHECK(!busy || gBusStops);
        CHECK(baldur_gpu_hang_patient()==busy);
    }
    {   /* Whose jobs are thrown away. */
        Lab lab;lab.open();
        regs[0x12]=kCpOnly;
        const uint32_t bad=lab.give(lab.shop,16),shop2=lab.give(lab.shop,17),film=lab.give(lab.film,18),server=lab.give(lab.server,19),
            shop3=lab.give(lab.shop,20),kernel=lab.give(lab.kernel,21);
        CHECK(lab.looksUntilHung(6));
        NativeAdrenoRecovery result{};
        CHECK(!lab.submit.recover(restart,nullptr,&ringclock,&result));
        CHECK(result.fence==bad && result.guilty==&lab.shop.vm && result.replayed==5);
        CHECK(!inRing(16) && inRing(18) && inRing(19) && inRing(21) && inRing(17)==!busy && inRing(20)==!busy);
        CHECK(baldur_gpu_hang_ask(gNow)==busy && !baldur_gpu_hang_ask(gNow+61000000));
        CHECK(lab.submit.wait(bad,&ringclock,1000)==kIOReturnAborted);
        fencemem[1]=kernel;
        CHECK(lab.submit.wait(shop2,&ringclock,1000)==(busy?kIOReturnAborted:kIOReturnSuccess));
        CHECK(lab.submit.wait(shop3,&ringclock,1000)==(busy?kIOReturnAborted:kIOReturnSuccess));
        CHECK(!lab.submit.wait(film,&ringclock,1000) && !lab.submit.wait(server,&ringclock,1000) && !lab.submit.wait(kernel,&ringclock,1000));
        CHECK(!lab.submit.retireCompleted() && !lab.submit.outstanding());
        CHECK(logged("and 2 more of the same program")==busy);
        regs[0x12]=kWorking;                /* the program goes on */
        const uint32_t next=lab.give(lab.shop,22);
        CHECK(!lab.look());fencemem[1]=next;CHECK(!lab.submit.wait(next,&ringclock,1000));
    }
    {   /* WindowServer's own hang costs it one frame, not the queue. */
        Lab lab;lab.open();
        for(int i=0;i<10;++i)fencemem[1]=lab.give(lab.film,30);   /* fences the test before this one has not lost */
        CHECK(!lab.submit.retireCompleted());
        regs[0x12]=kCpOnly;
        const uint32_t bad=lab.give(lab.server,16),second=lab.give(lab.server,17);
        CHECK(lab.looksUntilHung(6));
        NativeAdrenoRecovery result{};
        CHECK(!lab.submit.recover(restart,nullptr,&ringclock,&result) && result.fence==bad && inRing(17));
        fencemem[1]=second;CHECK(!lab.submit.wait(second,&ringclock,1000));
    }
    if(!busy)CHECK(gLog.empty());
    std::printf("PASS test_submit mode %u\n",gMode);
    return 0;
}

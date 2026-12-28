// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro commit 3365412ecd7bfe63fd7a7c83e309a25c8bec6119
// Copyright (c) 2026 Leo Zhang.
// VideoToolbox paravirtual decoder host on the Iris VPU: H.264, HEVC, VP9 and AV1, each stream its own core session.
#include <IOKit/IOLib.h>
#include <sys/proc.h>
#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/thread.h>
#include <kern/clock.h>
#include "BaldurVideoLog.h"
#include "Sm8750VideoVTWire.h"
#include "Sm8750VideoVTContract.h"
#include "Sm8750VideoHevcRandomAccess.h"
#include "Sm8750VideoVTEncHost.h"
#include "Sm8750VideoVTSurface.h"
#include "Sm8750VideoVTCallerSurface.h"
#include "../VideoOps.h"
#include "../VideoSmmu.h"
#include "../VideoStreamState.h"
#include "../VideoZeroCopy.h"
#include "../VideoLoad.h"
using namespace vtwire;
using sm8750video::native::Frame;
namespace contract = sm8750video::vtcontract;
extern "C" {
volatile uint32_t baldur_video_vthost_sessions, baldur_video_vthost_frames_in, baldur_video_vthost_frames_out, baldur_video_vthost_errors;
volatile uint32_t baldur_video_vthost_error_stage, baldur_video_vthost_replies, baldur_video_vthost_unknown, baldur_video_vthost_last_unknown;
volatile int32_t baldur_video_vthost_error_value;
boolean_t pmap_valid_address(uint64_t pa);
vm_offset_t phystokv_range(uint64_t pa, vm_size_t *length);
}
namespace {
constexpr int kBadData = -12909, kUnsupported = -12910, kBadState = -12903, kDecodeError = -12911, kNoMemory = -12904;
// kVTVideoDecoderNotAvailableNowErr: the core's budget is spent; VideoToolbox's callers fall back to software for this stream.
constexpr int kNotAvailableNow = -12913, kEncoderNotAvailableNow = -12915;
struct Client;
struct Session {
  Client *client = nullptr;
  uint8_t uuid[16] = {};
  uint32_t native = 0, selectedCodec = 0;
  IOLock *lock = nullptr;
  bool started=false, stopping=false, invalidating=false, workerRunning=false;
  // baldur-video-fix=1: a dinv waits here for the worker, which answers it as its last act (lastAnswers). invalidating stays false; closing: the
  // session goes away now, nobody waits for the guest any more.
  bool invalidatePending=false, closing=false;
  uint64_t invalidateRequest=0;
  sm8750video::stream::Owed owed;
  uint64_t retryUntil=0;   // a full queue is tried again until then (deliver)
  sm8750video::codec::Config config;
  sm8750video::hevcra::State hevcAccess{true};
  sm8750video::hevc::PocTracker hevcPoc;
  uint64_t hevcDecodeOrder = 0;
  bool nativeInputSubmitted = false;
  sm8750video::stream::Ledger frames;
  struct Input { uint8_t *bytes=nullptr; uint32_t size=0, allocBytes=0; uint64_t reply=0, deadline=0; bool dropNoOutput=false; } inputs[sm8750video::stream::Credits];
  contract::RejectedFrames rejected;
  bool finishWanted=false;
  uint64_t finishRequest=0;
  uint32_t finishType=0;
  // A VTTileDecompressionSession (dsts): each dtil's crop goes to its place in the canvas it names, which it holds until its
  // TDem; VideoToolbox ignores DecodeTile's status (26C5035r 0x196dfcc84), so every accepted dtil is owed exactly one TDem.
  bool tiles=false;
  struct Tile { contract::Placement at; uint8_t canvas[16]={}; sm8750video::vtsurface::Caller surface; } tile[sm8750video::stream::Credits];
  int firstError=0, closeError=0;
  uint64_t nextRequest=100;
  sm8750video::stream::Guest guest;
  uint32_t replySurfaceID=0;
  bool replyHasSurface=false;
  int replyError=0;
  uint8_t replyUuid[16]={};
  unsigned surfaceLookups=0,surfaceRefusals=0;
  uint64_t copyFrames=0,copyTotalUs=0,copyMaxUs=0,workerWakeups=0,irqMissed=0;
  Frame frame;
  bool zcReady = false, zcLoggedBound = false, zcDbufPending = false;
  uint32_t dpbaExtRight = 0, dpbaExtBottom = 0;
  uint64_t zcDbufToken = 0, zcFrames = 0, zcRefused = 0;
  const char *zcLastRefusal = "none";
  int zcDbufFrameIdx = -1;
  struct ZcRaw {
    bool active = false, direct = false;
    uint32_t iova = 0;
    int slot = -1;
    uint32_t surfaceID = 0;
    uint8_t uuid[16] = {};
    sm8750video::vtsurface::Caller surface;   // held from its Dbuf reply until the frame is emitted
  } zcRaw[sm8750video::stream::Raws];
  bool frameDbufSent[sm8750video::stream::Credits] = {};
  bool rawForFrame[sm8750video::stream::Raws] = {}; // an internal buffer went to the firmware in a frame's place: no surface came for it, or it shows nothing
  unsigned spareSurfaces = 0; // surfaces the firmware holds beyond one for each frame: a frame that asked for one had no picture
  uint64_t currentToken=0;
  bool current=false, currentAccepted=false, currentEmitted=false, currentImage=false;
  int currentError=0;
  unsigned guestHighWater=0;
  contract::FragmentAssembler frag;
};
struct Client {
  void *transport = nullptr;
  bool (*send)(void *, const uint8_t *, uint32_t) = nullptr;
  task_t task = nullptr;
  int pid = 0;
  IOLock *lock = nullptr;
  Session *sessions[sm8750video::vload::kMaxSessions] = {};   // by the UUID each +dec names
  void *encoders[sm8750video::vload::kMaxSessions] = {};      // by the UUID each +enc names
};
Session *find(Client *c, const uint8_t uuid[16]);
void failure(Session *s, uint32_t stage, int error) {
  baldur_video_vthost_errors = baldur_video_vthost_errors + 1;
  baldur_video_vthost_error_stage = stage;
  baldur_video_vthost_error_value = error;
  if (s) { IOLockLock(s->lock); if (!s->firstError) s->firstError = error; IOLockUnlock(s->lock); baldur_video_native_wake(); }
  baldur_video_log("vt: first-error stage %u status %d session %u", stage, error, s ? s->native : 0);
}
bool send(Client *c, const Writer &w, const uint8_t *b) {
  const bool ok = w.ok() && c->send(c->transport,b,w.size());
  if (ok) baldur_video_vthost_replies = baldur_video_vthost_replies + 1;
  else failure(nullptr,20,kDecodeError);
  return ok;
}
bool status(Client *c, const Header &h, int error, bool say = true) {
  uint8_t b[128]; Writer w(b,sizeof b);w.header(h.type,FlagReply,h.uuid,h.request);w.s32(cc(",err"),error);
  if (say && (error || h.type == cc("dsta") || h.type == cc("dinv")))
    baldur_video_log("vt: reply %c%c%c%c request %llu status %d",int(h.type>>24),int((h.type>>16)&255),int((h.type>>8)&255),int(h.type&255),h.request,error);
  return send(c,w,b);
}
// The surface the client named in a Dbuf reply, as the client itself may see it.
bool lookupSurface(Session *s,uint32_t id,sm8750video::vtsurface::Caller &c){
  if(!sm8750video::vtsurface::resolve(s->client->task,id,c)){
    if(!s->surfaceRefusals++)baldur_video_log("vt: surface %u refused to pid %d session %u",id,s->client->pid,s->native);
    failure(s,42,kBadData);return false;
  }
  ++s->surfaceLookups;
  if(contract::surface(c.layout,s->config.s.width,s->config.s.height,s->config.pixelFormat()))return true;
  sm8750video::vtsurface::release(c);failure(s,42,kBadData);return false;
}
// Through the cacheable physical aperture, cleaning each written span to PoC for non-coherent readers.
bool copyToDescriptor(const Frame &f,const contract::Surface &v,IOMemoryDescriptor *md,uint64_t baseOff,const contract::Placement *at=nullptr){
  if(!f.cpu||!md||baseOff>md->getLength()||v.size>md->getLength()-baseOff)return false;
  struct PhysicalWindow {
    IOMemoryDescriptor *md;
    uint64_t baseOff,limit;
    bool operator()(uint64_t offset,uint8_t *&va,uint64_t &len) const {
      if(offset>=limit)return false;
      IOByteCount segLen=0;
      const addr64_t pa=md->getPhysicalSegment(IOByteCount(baseOff+offset),&segLen,kIOMemoryMapperNone);
      if(!pa||!segLen)return false;
      const uint64_t maxWant=limit-offset;
      vm_size_t run=segLen<maxWant?vm_size_t(segLen):vm_size_t(maxWant);
      if(!pmap_valid_address(pa))return false; // BALDUR: this kernel has no arm_aperture_contains_pa; a managed page is in the physical map
      const vm_offset_t addr=phystokv_range(pa,&run);
      if(!addr||!run||run>maxWant||run>UINTPTR_MAX-addr)return false;
      va=reinterpret_cast<uint8_t *>(addr);
      len=uint64_t(run);
      return true;
    }
  } window{md,baseOff,v.size};
  struct Publisher {
    uintptr_t line;
    Publisher(){uint64_t ctr;__asm__ volatile("mrs %0, ctr_el0":"=r"(ctr));line=uintptr_t(4)<<((ctr>>16)&15);}
    void clean(const uint8_t *start,uint64_t length) const {
      if(!length)return;
      const uintptr_t step=line;
      const uintptr_t end=uintptr_t(start)+uintptr_t(length);
      for(uintptr_t a=uintptr_t(start)&~(step-1);;a+=step){
        __asm__ volatile("dc civac, %0"::"r"(a):"memory");
        if(end-a<=step)break;
      }
    }
    void finish() const {__asm__ volatile("dsb sy":::"memory");}
  } publisher;
  const uint8_t *src=const_cast<const uint8_t *>(f.cpu);
  return at?sm8750video::vtsurface::copyTileAndPublishSegments(f.layout,f.length,src,v,*at,window,publisher):
            sm8750video::vtsurface::copyAndPublishSegments(f.layout,f.length,src,v,window,publisher);
}
// The decoded picture into the client's surface, inside IOSurface's device lock.
bool copyFrame(Session *s,const Frame &f,sm8750video::vtsurface::Caller &c) {
  if(!f.memory || f.memory->getLength()<f.length || !f.cpu || !contract::layout(f.layout,f.length) || !contract::surface(c.layout,f.layout.width,f.layout.height,f.layout.format)){failure(s,60,kBadData);return false;}
  const IOReturn prepared=c.memory->prepare();
  if(prepared){failure(s,61,int(prepared));return false;}
  bool ok=sm8750video::vtsurface::lock(c,sm8750video::vtsurface::kLockWrite);
  if(ok){
    ok=copyToDescriptor(f,c.layout,c.memory,c.offset);
    sm8750video::vtsurface::unlock(c);
  }
  const IOReturn completed=c.memory->complete();
  if(completed){failure(s,83,int(completed));ok=false;}
  if(!ok)failure(s,62,kNoMemory);
  return ok;
}
// A tile's crop into its place in the canvas, inside IOSurface's device lock.
bool copyTile(Session *s,const Frame &f,Session::Tile &t) {
  if(!f.memory || f.memory->getLength()<f.length || !f.cpu || !contract::layout(f.layout,f.length) ||
     !contract::placement(t.surface.layout,f.layout.format,f.layout.width,f.layout.height,t.at)){failure(s,60,kBadData);return false;}
  const IOReturn prepared=t.surface.memory->prepare();
  if(prepared){failure(s,61,int(prepared));return false;}
  bool ok=sm8750video::vtsurface::lock(t.surface,sm8750video::vtsurface::kLockWrite);
  if(ok){
    ok=copyToDescriptor(f,t.surface.layout,t.surface.memory,t.surface.offset,&t.at);
    sm8750video::vtsurface::unlock(t.surface);
  }
  const IOReturn completed=t.surface.memory->complete();
  if(completed){failure(s,83,int(completed));ok=false;}
  if(!ok)failure(s,62,kNoMemory);
  return ok;
}
uint64_t nowUs(){uint64_t t;clock_get_uptime(&t);uint64_t ns;absolutetime_to_nanoseconds(t,&ns);return ns/1000;}
uint64_t nowMs(){uint64_t t;clock_get_uptime(&t);uint64_t ns;absolutetime_to_nanoseconds(t,&ns);return ns/1000000;}
void releaseSurfaces(Session *s){
  for(auto &zr:s->zcRaw){sm8750video::vtsurface::release(zr.surface);zr={};}
  for(auto &t:s->tile){sm8750video::vtsurface::release(t.surface);t={};}
}
// The message a frame's or tile's original request and completion use.
uint32_t replyType(const Session *s){return s->tiles?cc("dtil"):cc("dfrm");}
// Caller holds the session lock.
bool sendRequest(Session *s,const Writer &w,const uint8_t *b,uint64_t id,uint32_t type){
  if(!send(s->client,w,b))return false;
  s->owed.add(id,type);return true;
}
bool request(Session *s,Writer &w,const uint8_t *b,uint64_t id,uint32_t type){
  // Queue transport while holding the cancellation fence. The send callback
  // only appends to the receive queue; selector3/guest ACK runs independently.
  IOLockLock(s->lock);const bool live=!s->stopping&&!s->invalidating&&!s->firstError;const bool admitted=live&&s->guest.begin(id,type,nowMs());
  s->replyHasSurface=false;s->replyError=kDecodeError;
  const bool ok=admitted&&sendRequest(s,w,b,id,type);IOLockUnlock(s->lock);
  // A session that is being ended is no failure: its frames complete without an error.
  if(!ok&&(live||!baldurvideo::gFix))failure(s,30,kDecodeError);return ok;
}
// For what a session still has to say when it ends; only its worker may call it, and holds the session lock (given up while it waits). A lost reply or
// completion hangs its caller, so with baldur-video-fix=1 a full queue is tried again, for two seconds a session and two more for dinv's answer.
template <typename Send> bool deliver(Session *s,Send attempt){
  for(;;){
    if(attempt())return true;
    if(!baldurvideo::gFix||s->closing)return false;
    if(!s->retryUntil)s->retryUntil=nowMs()+2000;
    if(nowMs()>=s->retryUntil){baldur_video_log("vt: the guest does not empty its queue, a message is lost");return false;}
    IOLockUnlock(s->lock);IOSleep(5);IOLockLock(s->lock);
  }
}
// Caller holds the session lock; exactly one original reply may be claimed.
bool syncReply(Session *s,sm8750video::stream::Record &f,int error,bool last=false){
  const bool success=!error&&!s->stopping&&!s->invalidating&&!s->firstError;
  const uint64_t id=f.completion.claimReply(success,nowMs());
  if(!id)return false;
  uint8_t b[128];Writer w(b,sizeof b);w.header(replyType(s),FlagReply,s->uuid,id);
  w.s32(cc(",err"),success?0:(error?error:kDecodeError));w.u32(cc(",inf"),0);
  return last?deliver(s,[&]{return send(s->client,w,b);}):send(s->client,w,b);
}
// Demt (,frm and the Dbuf surface's UUID) or a tile's TDem (,til and its canvas's UUID; 26C5035r host 0x1972099d0).
uint32_t completionMessage(const Session *s,Writer &w,uint64_t id,int64_t token,int error,uint32_t info,const uint8_t *uuid){
  const uint32_t type=s->tiles?cc("TDem"):cc("Demt");
  w.header(type,FlagHostRequest,s->uuid,id);w.s64(s->tiles?cc(",til"):cc(",frm"),token);w.s32(cc(",err"),error);
  w.u32(cc(",inf"),info);if(uuid)w.uuid(cc(",uui"),uuid);
  return type;
}
void emitCompletion(Session *s,int error,bool image,const uint8_t *uuid){
  IOLockLock(s->lock);auto *record=s->currentAccepted?s->frames.find(s->currentToken):nullptr;
  const bool allowed=!s->stopping&&!s->invalidating&&!s->firstError&&(!record||(!record->completion.expired(nowMs())&&record->completion.claimEmit()));
  const uint32_t async=record?(record->flags&1):1;IOLockUnlock(s->lock);
  if(!allowed)return;
  uint8_t b[192];const uint64_t id=s->nextRequest++;Writer w(b,sizeof b);
  // Asynchronous=1, FrameDropped=2.
  const uint32_t type=completionMessage(s,w,id,int64_t(s->currentToken),error,contract::completionInfo(async,image,error),uuid);
  s->currentError=error;s->currentImage=image&&!error;
  const bool sent=request(s,w,b,id,type);
  IOLockLock(s->lock);s->currentEmitted=sent;if(s->currentAccepted){auto *f=s->frames.find(s->currentToken);if(f){f->completion.sent(sent);if(sent||f->completion.synchronous)f->phase=sm8750video::stream::Phase::Emitted;}}IOLockUnlock(s->lock);
}
// A NULL no-output completion has no Dbuf UUID.
void emitFrame(Session *s,int error,const uint8_t *uuid=nullptr){emitCompletion(s,error,uuid!=nullptr,uuid);}
// The current tile, its canvas released: the copy failed or there was no picture to place.
void emitTile(Session *s,unsigned index,int error,bool image){
  sm8750video::vtsurface::release(s->tile[index].surface);
  uint8_t canvas[16];memcpy(canvas,s->tile[index].canvas,16);
  emitCompletion(s,error,image,canvas);
}
void settleCurrent(Session *s){
  IOLockLock(s->lock);
  if(s->currentAccepted && !s->frames.retire(s->currentToken) && !s->stopping){
    IOLockUnlock(s->lock);failure(s,73,kBadState);return;
  }
  s->guest.clear();s->current=false;s->currentAccepted=false;s->currentEmitted=false;
  IOLockUnlock(s->lock);
}
bool sendDbuf(Session *s,uint64_t token){
  uint8_t b[128];const uint64_t id=s->nextRequest++;Writer w(b,sizeof b);
  w.header(cc("Dbuf"),FlagHostRequest,s->uuid,id);w.s64(cc(",frm"),int64_t(token));
  return request(s,w,b,id,cc("Dbuf"));
}
bool deliverStageA(Session *s,uint32_t surfaceID,const uint8_t uuid[16],bool hasSurface,int replyError){
  sm8750video::vtsurface::Caller c;bool ok=!replyError&&hasSurface&&lookupSurface(s,surfaceID,c);
  IOLockLock(s->lock);const bool cancelled=s->stopping;IOLockUnlock(s->lock);
  if(ok&&!cancelled){
    const uint64_t copyStart=nowUs();
    ok=copyFrame(s,s->frame,c);
    if(ok){
      const uint64_t copyUs=nowUs()-copyStart;
      ++s->copyFrames;
      s->copyTotalUs+=copyUs;
      if(copyUs>s->copyMaxUs)s->copyMaxUs=copyUs;
    }
  }else ok=false;
  sm8750video::vtsurface::release(c);
  const int released=baldur_video_native_frame_release_ext(s->native,&s->frame,0,-1,false);
  if(released){failure(s,74,released);return false;}
  if(cancelled)return false;
  emitFrame(s,ok?0:kDecodeError,hasSurface?uuid:nullptr);
  return true;
}
// Caller holds the session lock. Never wait inside selector3: its caller holds the guest send mutex
// that Dbuf/Demt acknowledgement needs.
bool answerAdmission(Session *s,sm8750video::stream::Record &f,uint64_t id,bool deferred=false){
  // Cancellation may have happened between the worker's loop check and this
  // lock acquisition. Test it atomically with success enqueue/publication.
  if(s->stopping||s->invalidating||s->firstError||f.phase!=sm8750video::stream::Phase::Admitting)return false;
  uint8_t b[128];Writer w(b,sizeof b);w.header(replyType(s),FlagReply,s->uuid,id);
  w.s32(cc(",err"),0);w.u32(cc(",inf"),1);
  const bool sent=send(s->client,w,b);
  if(sent)s->frames.publish(f.token);
  else {
    // Only an immediate selector return can transfer completion ownership to
    // Apple's transport-error path. A deferred request still needs its reply.
    if(!deferred){f.phase=sm8750video::stream::Phase::Emitted;f.completion.forgo();}
    s->stopping=true;
  }
  return sent;
}
// Caller holds the session lock. A frame that ends without a picture: Asynchronous=1, FrameDropped=2. Invalidation is no error.
void emitDropped(Session *s,uint64_t token,const uint8_t *canvas){
  uint8_t b[192];Writer w(b,sizeof b);const uint64_t id=s->nextRequest++;
  const uint32_t type=completionMessage(s,w,id,int64_t(token),s->invalidatePending&&!s->firstError?0:kDecodeError,3,canvas);
  deliver(s,[&]{return sendRequest(s,w,b,id,type);});
}
#ifndef BALDUR_VIDEO_LAST_ANSWERS_MS
#define BALDUR_VIDEO_LAST_ANSWERS_MS 10000
#endif
// The worker's last act with baldur-video-fix=1; it holds the session lock. On the answer to dinv VideoToolbox drops the guest's session, which every
// Demt needs, and then waits for the frames without a limit (VTDecompressionSessionInvalidate): the guest must have taken every Demt first. Before,
// a program that closed a film with pictures still on their way hung in there; Chrome uses that thread for all its films. A guest that does not
// answer gets ten seconds; nobody but this thread and that caller waits. Not in the message's own thread: it holds the lock the answers need.
void lastAnswers(Session *s){
  const uint64_t until=nowMs()+BALDUR_VIDEO_LAST_ANSWERS_MS;
  while(s->owed.count&&!s->closing&&nowMs()<until){
    uint64_t deadline;clock_interval_to_deadline(100,kMillisecondScale,&deadline);
    IOLockSleepDeadline(s->lock,&s->owed,deadline,THREAD_UNINT);
  }
  if(s->owed.count)baldur_video_log("vt: the guest left %u requests without an answer (closing %u)",s->owed.count,unsigned(s->closing));
  s->owed.count=0;
  if(!s->invalidatePending)return;
  Header h;h.type=cc("dinv");h.request=s->invalidateRequest;memcpy(h.uuid,s->uuid,16);
  s->retryUntil=0;
  deliver(s,[&,say=true]()mutable{const bool first=say;say=false;return status(s->client,h,s->closeError?kDecodeError:0,first);});
  s->invalidatePending=false;
}
void attributes(Session *s,uint32_t codedW,uint32_t codedH);
void worker(void *arg,wait_result_t){
  Session *s=static_cast<Session *>(arg);thread_set_thread_name(current_thread(),"baldur-video-dec");
  const uint64_t irqStart=baldur_video_native_irq_count();
  for(;;){
    // Capture event generation before checking session state and HFI queues so
    // any decoder IRQ or client message arriving mid-pass skips blocking.
    const uint32_t seen=baldur_video_native_event_seq();
    bool progress=false;
    IOLockLock(s->lock);const bool stopping=s->stopping||s->firstError;IOLockUnlock(s->lock);if(stopping)break;
    IOLockLock(s->lock);
    auto *admission=s->frames.nextAdmission();
    bool expired=false;
    for(const auto &f:s->frames.frames)if(f.phase!=sm8750video::stream::Phase::Free&&f.completion.expired(nowMs()))expired=true;
    if(admission&&!s->stopping&&!s->invalidating&&!s->firstError){
      auto &in=s->inputs[unsigned(admission-s->frames.frames)];
      expired=expired||(in.reply&&nowMs()>=in.deadline);
      if(!expired&&in.reply&&s->frames.replyReady()){
        const uint64_t reply=in.reply;
        if(answerAdmission(s,*admission,reply,true)){in.reply=in.deadline=0;progress=true;}
      }
    }
    const bool admissionStopped=s->stopping||s->invalidating||s->firstError;
    IOLockUnlock(s->lock);
    // QT's asynchronous PV request has a 1.1 s reply deadline. A held reply
    // must fail explicitly while there is still time to wake that caller.
    if(expired){failure(s,77,kDecodeError);break;}
    if(admissionStopped)break;
    // StartSession already prepared input. Observe idle HFI errors too, before
    // the first AU and while waiting for a guest surface or Demt ACK.
    {const int rc=baldur_video_native_poll(s->native,&s->frame);if(rc<0){failure(s,70,rc);break;}if(!rc)progress=true;}
    IOLockLock(s->lock);const uint32_t stage=s->guest.type;const bool replied=s->guest.replied;
    const int replyError=s->replyError;const bool hasSurface=s->replyHasSurface;
    const uint32_t surfaceID=s->replySurfaceID;uint8_t uuid[16];memcpy(uuid,s->replyUuid,16);
    const bool timedOut=s->guest.expired(nowMs());
    IOLockUnlock(s->lock);
    if(timedOut){failure(s,30,kDecodeError);break;}
    if(stage&&replied){
      progress=true;
      if(stage==cc("Dbuf")){
        if(s->zcDbufPending){
          IOLockLock(s->lock);s->guest.clear();const bool cancelled=s->stopping;IOLockUnlock(s->lock);
          s->zcDbufPending=false;s->zcDbufToken=0;s->zcDbufFrameIdx=-1;
          if(cancelled)break;
          if(replyError||!hasSurface){
            const int freeIdx=baldur_video_native_raw_free_index(s->native);
            if(freeIdx<0){failure(s,31,replyError?replyError:kDecodeError);break;}
            const int rrc=baldur_video_native_raw_requeue(s->native,uint32_t(freeIdx),0,-1);
            if(rrc){failure(s,74,rrc);break;}
            if(freeIdx<int(sm8750video::stream::Raws))s->rawForFrame[freeIdx]=true;
            ++s->zcRefused;
            if(s->zcRefused==1||strcmp(s->zcLastRefusal,"dbuf-unavailable"))
              baldur_video_log("vt: zerocopy copy-fallback dbuf-unavailable session %u err %d surf %u",
                    s->native,replyError,unsigned(hasSurface));
            s->zcLastRefusal="dbuf-unavailable";
          }else{
            bool dupActive=false;
            for(unsigned j=0;j<sm8750video::stream::Raws;++j)
              if(s->zcRaw[j].active&&s->zcRaw[j].surfaceID==surfaceID){dupActive=true;break;}
            if(dupActive){failure(s,86,kBadState);break;}
            sm8750video::native::Layout l;sm8750video::vtsurface::Caller c;
            const bool gotSurf=baldur_video_native_layout(s->native,&l)&&lookupSurface(s,surfaceID,c);
            if(!gotSurf){sm8750video::vtsurface::release(c);failure(s,42,kBadData);break;}
            const int freeIdx=baldur_video_native_raw_free_index(s->native);
            if(freeIdx<0||freeIdx>=int(sm8750video::stream::Raws)||s->zcRaw[freeIdx].active){
              sm8750video::vtsurface::release(c);
              failure(s,75,kBadState);break;
            }
            const auto plan=contract::zeroCopyPlan(l,c.layout,c.offset,sm8750video::vsmmu::kZeroCopyBytes);
            const char *refusal=plan.refused;
            uint32_t zcIova=0;int zcSlot=-1;int bindRc=0;
            if(!refusal){
              // The VPU writes the surface from here to the frame's FBD: hold IOSurface's device lock that long.
              if(!sm8750video::vtsurface::lock(c,sm8750video::vtsurface::kLockWrite)){
                refusal="lock";
              }else{
                bindRc=baldur_video_native_zerocopy_bind(s->native,c.memory,plan.offset,l.bytes,&zcIova,&zcSlot);
                if(bindRc==sm8750video::kErrSmmu){
                  sm8750video::vtsurface::release(c);
                  failure(s,70,bindRc);break;
                }
                if(bindRc==1)refusal="slot-busy";
                else if(bindRc==sm8750video::kErrNoMemory)refusal="slots-full";
                else if(bindRc!=0)refusal="memory";
                if(refusal)sm8750video::vtsurface::unlock(c);
              }
            }
            if(!refusal){
              const int rrc=baldur_video_native_raw_requeue(s->native,uint32_t(freeIdx),zcIova,zcSlot);
              if(rrc){
                baldur_video_native_zerocopy_release_inflight(s->native,zcSlot);
                sm8750video::vtsurface::release(c);
                failure(s,74,rrc);break;
              }
              auto &zr=s->zcRaw[freeIdx];
              zr.active=true;zr.direct=true;zr.iova=zcIova;zr.slot=zcSlot;zr.surfaceID=surfaceID;
              memcpy(zr.uuid,uuid,16);zr.surface=c;
              if(!s->zcLoggedBound){
                s->zcLoggedBound=true;
                baldur_video_log("vt: zerocopy bound session %u slot %d iova %08x bytes %u",s->native,zcSlot,zcIova,l.bytes);
              }
            }else{
              const contract::Surface &v=c.layout;
              ++s->zcRefused;
              if(s->zcRefused==1||strcmp(s->zcLastRefusal,refusal))
                baldur_video_log("vt: zerocopy copy-fallback %s session %u sid %u fmt %08x/%08x p0 %llu/%llu p1 %llu/%llu want %u/%u crop %u/%u bindRc %d",
                      refusal,s->native,surfaceID,v.format,l.format,v.plane[0].offset,v.plane[0].stride,
                      v.plane[1].offset,v.plane[1].stride,l.stride,l.uvOffset,l.cropLeft,l.cropTop,bindRc);
              s->zcLastRefusal=refusal;
              const int rrc=baldur_video_native_raw_requeue(s->native,uint32_t(freeIdx),0,-1);
              if(rrc){
                sm8750video::vtsurface::release(c);
                failure(s,74,rrc);break;
              }
              auto &zr=s->zcRaw[freeIdx];
              zr.active=true;zr.direct=false;zr.iova=0;zr.slot=-1;zr.surfaceID=surfaceID;
              memcpy(zr.uuid,uuid,16);zr.surface=c;
            }
          }
        }else{
          if(!deliverStageA(s,surfaceID,uuid,hasSurface,replyError))break;
        }
      }else{
        if(replyError){failure(s,31,replyError);break;}
        if(s->currentAccepted&&s->currentImage)baldur_video_vthost_frames_out=baldur_video_vthost_frames_out+1;
        IOLockLock(s->lock);auto *completed=s->currentAccepted?s->frames.find(s->currentToken):nullptr;
        bool syncFailed=false;
        if(completed){
          if(!completed->completion.ack())syncFailed=true;
          else if(completed->completion.synchronous&&!syncReply(s,*completed,s->currentError))syncFailed=true;
        }
        IOLockUnlock(s->lock);
        if(syncFailed){failure(s,78,kDecodeError);break;}
        settleCurrent(s);
      }
    }
    if(!s->current&&!s->zcDbufPending){
      contract::RejectedFrame rejected;
      IOLockLock(s->lock);const bool reject=s->rejected.pop(rejected);IOLockUnlock(s->lock);
      if(reject){progress=true;s->current=true;s->currentToken=uint64_t(rejected.token);s->currentAccepted=false;emitFrame(s,rejected.error);}
      else if(s->frame.hasFrame()){
        progress=true;
        IOLockLock(s->lock);auto *f=s->frames.find(s->frame.token);
        const bool valid=f&&f->phase==sm8750video::stream::Phase::Submitted;
        const uint32_t flags=valid?f->flags:0;
        const int fIdx=valid?int(f-s->frames.frames):-1;
        if(valid)f->phase=sm8750video::stream::Phase::Delivering;
        IOLockUnlock(s->lock);
        if(!valid){failure(s,75,kBadData);break;}
        s->current=true;s->currentAccepted=true;s->currentToken=s->frame.token;
        if((flags&2)||s->frame.noOutput){
          uint32_t nextIova=0;int nextSlot=-1;bool requeue=false;
          if(s->frame.index!=~0u&&s->frame.index<sm8750video::stream::Raws&&s->zcRaw[s->frame.index].active){
            auto &zr=s->zcRaw[s->frame.index];
            if((zr.direct&&zr.slot!=s->frame.zeroCopySlot)||(!zr.direct&&s->frame.zeroCopySlot>=0)){failure(s,75,kBadData);break;}
            nextIova=zr.direct?zr.iova:0;nextSlot=zr.direct?zr.slot:-1;requeue=true;
          }else if(s->frame.zeroCopySlot>=0){failure(s,75,kBadData);break;}
          // The firmware holds one buffer for each frame that asked. What is left over when a frame asked and its buffer stays there is a spare
          // one; a buffer that went there in another frame's place goes back if this frame had asked for none.
          const uint32_t at=s->frame.index;const bool own=at<sm8750video::stream::Raws&&s->rawForFrame[at],asked=s->frameDbufSent[fIdx];
          if(baldurvideo::gJump&&!s->tiles&&own&&!asked)requeue=true;
          const int released=baldur_video_native_frame_release_ext(s->native,&s->frame,nextIova,nextSlot,requeue);
          if(released){failure(s,74,released);break;}
          if(own&&!requeue)s->rawForFrame[at]=false;
          if(baldurvideo::gJump&&!s->tiles&&asked&&!(own&&!requeue))++s->spareSurfaces;
          if(s->tiles)emitTile(s,unsigned(fIdx),0,false);else emitFrame(s,0);
        }else if(s->frame.index<sm8750video::stream::Raws&&s->zcRaw[s->frame.index].active){
          auto &zr=s->zcRaw[s->frame.index];
          if((zr.direct&&zr.slot!=s->frame.zeroCopySlot)||(!zr.direct&&s->frame.zeroCopySlot>=0)){failure(s,75,kBadData);break;}
          uint8_t zcUuid[16];memcpy(zcUuid,zr.uuid,16);
          if(zr.direct){
            const int released=baldur_video_native_frame_release_ext(s->native,&s->frame,0,-1,false);
            sm8750video::vtsurface::release(zr.surface);
            zr={};
            if(released){failure(s,74,released);break;}
            ++s->zcFrames;
            emitFrame(s,0,zcUuid);
          }else{
            const uint64_t copyStart=nowUs();
            const bool ok=copyFrame(s,s->frame,zr.surface);
            if(ok){
              const uint64_t copyUs=nowUs()-copyStart;
              ++s->copyFrames;s->copyTotalUs+=copyUs;if(copyUs>s->copyMaxUs)s->copyMaxUs=copyUs;
            }
            sm8750video::vtsurface::release(zr.surface);
            zr={};
            const int released=baldur_video_native_frame_release_ext(s->native,&s->frame,0,-1,false);
            if(released){failure(s,74,released);break;}
            emitFrame(s,ok?0:kDecodeError,zcUuid);
          }
        }else if(s->tiles){
          if(s->frame.zeroCopySlot>=0){failure(s,75,kBadData);break;}
          const uint64_t copyStart=nowUs();
          const bool ok=copyTile(s,s->frame,s->tile[fIdx]);
          if(ok){
            const uint64_t copyUs=nowUs()-copyStart;
            ++s->copyFrames;s->copyTotalUs+=copyUs;if(copyUs>s->copyMaxUs)s->copyMaxUs=copyUs;
          }
          const int released=baldur_video_native_frame_release_ext(s->native,&s->frame,0,-1,false);
          if(released){failure(s,74,released);break;}
          emitTile(s,unsigned(fIdx),ok?0:kDecodeError,ok);
        }else{
          if(s->frame.zeroCopySlot>=0){failure(s,75,kBadData);break;}
          uint64_t dbufTok=s->currentToken;
          const bool own=s->frame.index<sm8750video::stream::Raws&&s->rawForFrame[s->frame.index]; // went there in a frame's place: no surface is left over
          if(own)s->rawForFrame[s->frame.index]=false;
          IOLockLock(s->lock);
          if(fIdx>=0&&!s->frameDbufSent[fIdx]){
            s->frameDbufSent[fIdx]=true;
          }else if(!baldurvideo::gJump||!own){
            dbufTok=0;
            int bestIdx=-1;uint64_t bestSerial=UINT64_MAX;
            for(unsigned i=0;i<sm8750video::stream::Credits;++i){
              const auto &lf=s->frames.frames[i];
              if((lf.phase==sm8750video::stream::Phase::Queued||lf.phase==sm8750video::stream::Phase::SyncQueued||
                  lf.phase==sm8750video::stream::Phase::Submitted)&&
                 !(lf.flags&2)&&!s->frameDbufSent[i]&&!s->inputs[i].dropNoOutput&&lf.serial<bestSerial){
                bestSerial=lf.serial;bestIdx=int(i);
              }
            }
            if(bestIdx>=0){s->frameDbufSent[bestIdx]=true;dbufTok=s->frames.frames[bestIdx].token;}
            else if(baldurvideo::gJump){dbufTok=s->currentToken;++s->spareSurfaces;}
          }
          IOLockUnlock(s->lock);
          if(dbufTok||baldurvideo::gJump){   // 0 is a frame's number too
            sendDbuf(s,dbufTok);
          }else{
            failure(s,75,kBadState);break;
          }
        }
      }
    }
    if(s->zcReady&&!s->current&&!s->zcDbufPending&&!s->frame.hasFrame()){
      const int freeIdx=baldur_video_native_raw_free_index(s->native);
      if(freeIdx>=0||s->spareSurfaces){
        IOLockLock(s->lock);
        int pickIdx=-1;uint64_t pickSerial=UINT64_MAX,pickTok=0;bool pickNoOut=false;
        for(unsigned i=0;i<sm8750video::stream::Credits;++i){
          const auto &f=s->frames.frames[i];
          if((f.phase==sm8750video::stream::Phase::Queued||f.phase==sm8750video::stream::Phase::SyncQueued||
              f.phase==sm8750video::stream::Phase::Submitted)&&!s->frameDbufSent[i]&&!s->inputs[i].dropNoOutput&&f.serial<pickSerial){
            pickSerial=f.serial;pickIdx=int(i);pickTok=f.token;pickNoOut=(f.flags&2)!=0||s->tiles; // a tile's place is known: no Dbuf
          }
        }
        const bool spare=pickIdx>=0&&!pickNoOut&&s->spareSurfaces;
        if(freeIdx<0&&!spare)pickIdx=-1;
        if(pickIdx>=0){
          s->frameDbufSent[pickIdx]=true;
          if(spare)--s->spareSurfaces;
          else if(!pickNoOut){s->zcDbufPending=true;s->zcDbufToken=pickTok;s->zcDbufFrameIdx=pickIdx;}
        }
        IOLockUnlock(s->lock);
        if(pickIdx>=0){
          progress=true;
          if(spare)continue;
          if(pickNoOut){
            const int rrc=baldur_video_native_raw_requeue(s->native,uint32_t(freeIdx),0,-1);
            if(rrc){failure(s,74,rrc);break;}
            if(!s->tiles&&freeIdx<int(sm8750video::stream::Raws))s->rawForFrame[freeIdx]=true;
          }else if(!sendDbuf(s,pickTok)){s->zcDbufPending=false;s->zcDbufToken=0;s->zcDbufFrameIdx=-1;break;}
        }
      }
    }
    // A dropped initial RASL frame completes with a null image without HFI or Dbuf; EBD frees DMA input,
    // never frame credit.
    IOLockLock(s->lock);
    auto *queued=s->frames.nextQueued();int chosen=queued?int(queued-s->frames.frames):-1;
    const bool dropChosen=chosen>=0&&s->inputs[chosen].dropNoOutput;
    if(dropChosen){
      bool earlierInFlight=false;
      for(unsigned i=0;i<sm8750video::stream::Credits;++i){
        const auto &f=s->frames.frames[i];
        if(f.phase!=sm8750video::stream::Phase::Free&&f.serial<queued->serial){earlierInFlight=true;break;}
      }
      if(earlierInFlight||s->current||s->zcDbufPending||s->frame.hasFrame()){
        chosen=-1;
      }else{
        s->inputs[chosen].dropNoOutput=false;
        queued->phase=sm8750video::stream::Phase::Delivering;
        s->current=true;s->currentAccepted=true;s->currentToken=queued->token;
      }
    }else if(chosen>=0&&s->zcReady&&!(queued->flags&2)&&!s->frameDbufSent[chosen]){
      chosen=-1;
    }
    IOLockUnlock(s->lock);
    if(dropChosen&&chosen>=0){
      progress=true;
      if(s->tiles)emitTile(s,unsigned(chosen),0,false);else emitFrame(s,0);
    }else if(chosen>=0){
      auto &in=s->inputs[chosen];auto &record=s->frames.frames[chosen];
      const int rc=baldur_video_native_submit(s->native,in.bytes,in.size,record.token,&s->config);
      if(rc<0){failure(s,70,rc);break;}
      if(!rc){
        progress=true;
        IOFree(in.bytes,in.allocBytes);in={};
        IOLockLock(s->lock);if(!s->stopping)record.phase=sm8750video::stream::Phase::Submitted;IOLockUnlock(s->lock);
        if(!s->zcReady){
          if(!baldur_video_native_zerocopy_init(s->native)){failure(s,70,kNoMemory);break;}
          sm8750video::native::Layout l;
          if(!baldur_video_native_layout(s->native,&l)){failure(s,70,kBadState);break;}
          const auto wantA=sm8750video::zerocopy::directAttributes(l.width,l.height,l.codedWidth,l.codedHeight,l.bitdepth);
          if(!s->tiles&&(wantA.extendedPixelsRight!=s->dpbaExtRight||wantA.extendedPixelsBottom!=s->dpbaExtBottom))
            attributes(s,l.codedWidth,l.codedHeight);
          s->zcReady=true;
        }
      }
    }
    IOLockLock(s->lock);const bool finish=s->finishWanted;const bool rejectedPending=s->rejected.count!=0;IOLockUnlock(s->lock);
    if(finish&&chosen<0&&!s->current&&!s->zcDbufPending&&!s->frame.hasFrame()&&!rejectedPending){
      // Finish is a join, not EOS: keep pumping pictures and guest ACKs (preroll calls it with its first
      // picture in flight).
      IOLockLock(s->lock);const bool done=s->frames.pending==0;
      Header h;h.type=s->finishType;h.request=s->finishRequest;memcpy(h.uuid,s->uuid,16);
      const bool answered=done&&!s->stopping&&!s->invalidating&&!s->firstError;
      if(answered){s->finishWanted=false;status(s->client,h,0);progress=true;}
      IOLockUnlock(s->lock);
    }
    if(progress)continue;
    // Block until decoder IRQ, client input/reply/finish, stop/invalidate, or
    // the nearest active progress/guest/admission deadline (no periodic polling).
    const uint64_t nativeDeadlineUs=baldur_video_native_deadline_us(s->native);
    uint64_t deadlineUs=nativeDeadlineUs;
    IOLockLock(s->lock);
    const bool stoppingNow=s->stopping||s->invalidating||s->firstError;
    const bool guestWaiting=s->guest.type&&!s->guest.replied;
    if(guestWaiting){
      const uint64_t d=s->guest.deadline*1000ull;
      if(d<deadlineUs)deadlineUs=d;
    }
    for(const auto &f:s->frames.frames){
      if(f.phase!=sm8750video::stream::Phase::Free&&f.completion.synchronous&&!f.completion.replied){
        const uint64_t d=f.completion.deadline*1000ull;
        if(d<deadlineUs)deadlineUs=d;
      }
    }
    for(unsigned i=0;i<sm8750video::stream::Credits;++i){
      if(s->inputs[i].reply){
        const uint64_t d=s->inputs[i].deadline*1000ull;
        if(d<deadlineUs)deadlineUs=d;
      }
    }
    IOLockUnlock(s->lock);
    if(stoppingNow)continue;
    const uint64_t irqBefore=baldur_video_native_irq_count();
    const int waited=baldur_video_native_wait(seen,deadlineUs);
    if(waited==1||waited==2)++s->workerWakeups;
    if((waited==2||waited==3)&&nativeDeadlineUs!=UINT64_MAX&&!guestWaiting&&baldur_video_native_irq_count()==irqBefore){
      ++s->irqMissed;
      baldur_video_log("vt: progress timeout without decoder IRQ, polling HFI queue (session %u missed %llu irqs %llu)",
            s->native,(unsigned long long)s->irqMissed,(unsigned long long)irqBefore);
      if(deadlineUs<nativeDeadlineUs){
        // Admission/sync timeout fired before nativeDeadlineUs: still poll HFI once.
        const int rc=baldur_video_native_poll(s->native,&s->frame);
        if(rc<0){failure(s,70,rc);break;}
      }
    }
  }
  // Cancellation suppresses success before STOP/CLOSE. Old epoch replies cannot
  // enter a new session: teardown joins this worker before releasing the client.
  IOLockLock(s->lock);const bool invalidated=s->invalidating;s->stopping=true;s->guest.cancel();
  const bool finish=s->finishWanted;const uint64_t finishID=s->finishRequest;s->finishWanted=false;
  // Error dispositions are sent exactly once. Invalidation instead aborts the
  // old epoch and joins; it never sends a successful late frame.
  // With baldur-video-fix=1 invalidated is never true here: whatever ended the session, each accepted frame completes exactly once.
  if(!invalidated && s->current && !s->currentAccepted && !s->currentEmitted)emitDropped(s,s->currentToken,nullptr);
  if(s->tiles)for(unsigned i=0;i<sm8750video::stream::Credits;++i)
    if(sm8750video::stream::exitEmit(s->frames.frames[i],true,invalidated))emitDropped(s,s->frames.frames[i].token,s->tile[i].canvas);
  // A synchronous original has exactly one reply owner on every path; never emit a second frame after a
  // Demt attempt or allow a late successful reply.
  for(auto &f:s->frames.frames)if(f.phase!=sm8750video::stream::Phase::Free&&f.completion.synchronous){
    syncReply(s,f,kDecodeError,true);f.phase=sm8750video::stream::Phase::Emitted;
  }
  // A held async dfrm still needs a deferred reply with ,inf to unblock VT's
  // synchronous RPC. On invalidation reply with error + ,inf=0 and suppress
  // Demt; on decoder failure admit (,err=0, ,inf=1) and let the cleanup Demt
  // loop below retire the token so WaitForAsynchronousFrames cannot deadlock.
  for(unsigned i=0;i<sm8750video::stream::Credits;++i)if(s->inputs[i].reply){
    const uint64_t req=s->inputs[i].reply;
    s->inputs[i].reply=s->inputs[i].deadline=0;
    const auto plan=sm8750video::stream::heldCleanupPlan(invalidated,kDecodeError);
    uint8_t b[128];Writer w(b,sizeof b);w.header(replyType(s),FlagReply,s->uuid,req);
    w.s32(cc(",err"),plan.error);w.u32(cc(",inf"),plan.info);
    const bool sent=deliver(s,[&]{return send(s->client,w,b);});
    sm8750video::stream::completeHeldReply(s->frames.frames[i],plan,sent);
  }
  contract::RejectedFrame rejection;
  while(s->rejected.pop(rejection))if(!invalidated)emitDropped(s,uint64_t(rejection.token),nullptr);
  if(!s->tiles)for(auto &f:s->frames.frames)if(sm8750video::stream::exitEmit(f,false,invalidated)){emitDropped(s,f.token,nullptr);f.phase=sm8750video::stream::Phase::Emitted;}
  s->frames.cancel();IOLockUnlock(s->lock);
  baldur_video_native_cancel(s->native);
  if(s->frame.hasFrame())baldur_video_native_frame_release(s->native,&s->frame);
  s->closeError=baldur_video_native_close(s->native);
  releaseSurfaces(s);
  baldur_video_log("vt: surface final lookups %u refused %u",s->surfaceLookups,s->surfaceRefusals);
  s->zcReady=false;s->zcDbufPending=false;s->zcDbufToken=0;s->zcDbufFrameIdx=-1;
  for(unsigned i=0;i<sm8750video::stream::Credits;++i)s->frameDbufSent[i]=false;
  s->spareSurfaces=0;
  for(auto &raw:s->rawForFrame)raw=false;
  for(auto &in:s->inputs)if(in.bytes){IOFree(in.bytes,in.allocBytes);in={};}
  if(finish){Header h;h.type=s->finishType;h.request=finishID;memcpy(h.uuid,s->uuid,16);IOLockLock(s->lock);deliver(s,[&,say=true]()mutable{const bool first=say;say=false;return status(s->client,h,kDecodeError,first);});IOLockUnlock(s->lock);}
  baldur_video_log("vt: worker close session %u status %d pending0 cancelled %u high-water %u worker-joined-next 1",
        s->native,s->closeError,s->frames.cancelled,s->frames.highWater);
  const uint64_t sessionIrqs=baldur_video_native_irq_count()-irqStart;
  baldur_video_log("vt: copy stats session %u frames %llu total-us %llu max-us %llu irqs %llu wakeups %llu zc-frames %llu zc-refused %llu last-refusal %s",
        s->native,(unsigned long long)s->copyFrames,(unsigned long long)s->copyTotalUs,(unsigned long long)s->copyMaxUs,
        (unsigned long long)sessionIrqs,(unsigned long long)s->workerWakeups,(unsigned long long)s->zcFrames,
        (unsigned long long)s->zcRefused,s->zcLastRefusal);
  IOLockLock(s->lock);s->native=0;if(baldurvideo::gFix)lastAnswers(s);s->workerRunning=false;IOLockWakeup(s->lock,&s->workerRunning,false);IOLockUnlock(s->lock);
  thread_terminate(current_thread());
}
void teardown(Session *s) {
  IOLockLock(s->lock);s->invalidating=!baldurvideo::gFix;s->stopping=s->closing=true;IOLockWakeup(s->lock,&s->owed,false);
  baldur_video_native_wake();
  while(s->workerRunning)IOLockSleep(s->lock,&s->workerRunning,THREAD_UNINT);
  IOLockUnlock(s->lock);
  s->frag.reset([](void *p,uint32_t sz){IOFree(p,sz);});
  if(s->native){s->closeError=baldur_video_native_close(s->native);s->native=0;}
  releaseSurfaces(s);
  baldur_video_log("vt: invalidate safe worker-joined 1 surfaces-released 1 close-status %d",s->closeError);
}
void destroy(Session *s){if(!s)return;teardown(s);IOLockFree(s->lock);delete s;}
Session *find(Client *c, const uint8_t uuid[16]) {
  for(Session *s:c->sessions)if(s&&!memcmp(s->uuid,uuid,16))return s;
  return nullptr;
}
bool descriptor(Client *c,const Header &h,const uint8_t *m,uint32_t n,contract::FormatReport &r,sm8750video::codec::Config *config) {
  const bool valid=contract::formatRequest(m,n,r,config);
  baldur_video_log("vt: format %c%c%c%c request %llu pid %d fds-type %08x bytes %u declared %u codec %08x size %ux%u extensions %u atoms %u terminal-zero4 %u avcC %u decision %s",
    int(h.type>>24),int((h.type>>16)&255),int((h.type>>8)&255),int(h.type&255),h.request,c->pid,
    r.parameterType,r.bytes,r.declared,r.codec,r.width,r.height,r.extensionBytes,r.atomBytes,unsigned(r.terminalZero),r.avcBytes,r.decision);
  if(!valid&&!strcmp(r.decision,"hevc-native-envelope"))
    baldur_video_log("vt: HEVC decline pid %d request %llu size %ux%u native-reserve 0 before-PAS-HFI 1 status %d",c->pid,h.request,r.width,r.height,kUnsupported);
  return valid;
}
void attributes(Session *s,uint32_t codedW,uint32_t codedH) {
  Plist *p=new Plist();if(!p){failure(s,10,kNoMemory);return;}
  uint8_t b[768];
  const int attrs=contract::pixelBufferAttributes(*p,s->config.s.width,s->config.s.height,codedW,codedH,s->config.pixelFormat(),s->config.depth);
  Writer w(b,sizeof b);w.header(cc("Dpba"),0,s->uuid,0);w.plist(cc(",pba"),*p,attrs);send(s->client,w,b);delete p;
  const auto a=sm8750video::zerocopy::directAttributes(s->config.s.width,s->config.s.height,codedW,codedH,s->config.depth);
  s->dpbaExtRight=a.extendedPixelsRight;
  s->dpbaExtBottom=a.extendedPixelsBottom;
  baldur_video_log("vt: Dpba active %ux%u coded %ux%u codec %08x format %08x depth %u bprAlign %u planeAlign %u extBottom %u extRight %u",
        s->config.s.width,s->config.s.height,codedW,codedH,s->config.format(),s->config.pixelFormat(),s->config.depth,
        a.bytesPerRowAlignment,a.planeAlignment,a.extendedPixelsBottom,a.extendedPixelsRight);
}
// dsta, or dsts for a tile session, which first tells the guest (TDsr, one way as 26C5035r's host 0x1972097c4 sends it)
// the canvas it writes and the tiles it takes.
int start(Session *s,const Header &h,const uint8_t *m,uint32_t n,bool tiles) {
  IOLockLock(s->lock);const bool started=s->started||s->stopping;IOLockUnlock(s->lock);if(started)return kBadState;
  contract::FormatReport r;if(!descriptor(s->client,h,m,n,r,&s->config)||s->config.format()!=s->selectedCodec)return kUnsupported;
  struct Room{uint8_t *p=nullptr;uint32_t n=0;~Room(){if(p)IOFree(p,n);}} room;
  if(tiles){
    room.n=baldurvideo::gFix?contract::kTileStartBytes:contract::kTileStartBytesBefore;
    room.p=static_cast<uint8_t *>(IOMalloc(room.n));if(!room.p)return kNoMemory;
  }
  Writer w(room.p,room.n);
  if(tiles){
    Plist *p=new Plist();if(!p)return kNoMemory;
    const bool fits=contract::tileStart(w,s->uuid,s->config.pixelFormat(),*sm8750video::caps::findById(s->config.codec()),*p);delete p;
    if(!fits)return kNoMemory;
  }
  const int rc=baldur_video_native_open(&s->native);if(rc)return kNotAvailableNow; // BALDUR: a core out of service is not this stream's fault either
  if(const int prc=baldur_video_native_prepare(s->native,&s->config)){
    s->closeError=baldur_video_native_close(s->native);s->native=0;return prc==-16||s->closeError?kNotAvailableNow:kDecodeError;
  }
  const auto initAttr=sm8750video::zerocopy::directAttributes(s->config.s.width,s->config.s.height,
                                                             s->config.s.codedWidth,s->config.s.codedHeight,s->config.depth);
  s->dpbaExtRight=initAttr.extendedPixelsRight;
  s->dpbaExtBottom=initAttr.extendedPixelsBottom;
  // Without its requirements the guest would send no tile and wait. Before baldur-video-fix=1 nobody looked whether they were sent.
  if(tiles&&baldurvideo::gFix&&!send(s->client,w,room.p)){s->closeError=baldur_video_native_close(s->native);s->native=0;return kNoMemory;}
  s->tiles=tiles;s->started=true;s->workerRunning=true;thread_t t=nullptr;
  if(kernel_thread_start(worker,s,&t)!=KERN_SUCCESS){s->workerRunning=false;s->stopping=true;s->closeError=baldur_video_native_close(s->native);s->native=0;return kNoMemory;}
  thread_deallocate(t);
  if(tiles){if(!baldurvideo::gFix)send(s->client,w,room.p);}else attributes(s,s->config.s.codedWidth,s->config.s.codedHeight);
  baldur_video_log("vt: %s native session %u %ux%u codec %08x profile %u level %u depth %u",tiles?"dsts tile":"dsta",
        s->native,s->config.s.width,s->config.s.height,s->config.format(),s->config.s.profile,s->config.s.level,s->config.depth);
  return 0;
}
int admit(Session *s,uint64_t request,contract::InputReport &r,sm8750video::vtsurface::Caller &canvas){
  IOLockLock(s->lock);
  if(!s->started||s->stopping||s->firstError||s->finishWanted||s->frames.pending==sm8750video::stream::Credits||s->frames.find(uint64_t(r.token))){
    IOLockUnlock(s->lock);r.decision="state-or-credit-or-duplicate";return kBadState;
  }
  bool dropNoOutput=false,craRestart=false;
  uint32_t hevcType=0;
  int32_t hevcPoc=0;
  auto nextHevcPoc=s->hevcPoc;
  uint64_t nextDecodeOrder=s->hevcDecodeOrder;
  if(s->config.isHevc()){
    if(!r.picture.hasPoc){IOLockUnlock(s->lock);r.decision="hevc-poc-invalid";return kBadData;}
    // After a jump a CRA starts a new sequence, as at the start of a session: its RASL pictures have no references.
    craRestart=baldurvideo::gJump&&r.restart&&r.picture.nalType==21;
    hevcType=craRestart?16:r.picture.nalType;
    const bool irap=hevcType>=16&&hevcType<=21;
    const bool firstIrap=s->hevcAccess.phase()==sm8750video::hevcra::Phase::WaitingFirstIrap;
    const bool resetMsb=irap&&(firstIrap||hevcType!=21);
    bool pocOk=false;
    hevcPoc=nextHevcPoc.compute(r.picture.pocLsb,r.picture.pocBits,resetMsb,&pocOk);
    if(!pocOk){IOLockUnlock(s->lock);r.decision="hevc-poc-overflow";return kBadData;}
    const uint64_t decodeOrder=nextDecodeOrder+1;
    auto previewAccess=s->hevcAccess;
    const auto decision=previewAccess.admit({hevcType,hevcPoc,decodeOrder});
    if(decision==sm8750video::hevcra::Decision::Reject){
      IOLockUnlock(s->lock);r.decision="hevc-random-access";return kBadData;
    }
    nextHevcPoc.commit(hevcType,r.picture.temporalId,r.picture.pocLsb,hevcPoc);
    nextDecodeOrder=decodeOrder;
    dropNoOutput=(decision==sm8750video::hevcra::Decision::DropNoOutput);
  }
  const bool first=!dropNoOutput&&!s->nativeInputSubmitted;
  const uint32_t extra = first ? s->config.parameterBytes() : 0u;
  if (r.bytes > contract::kMaxAuBytes || extra > contract::kMaxAuBytes - r.bytes) {
    IOLockUnlock(s->lock);r.decision="sample-too-large";return kBadData;
  }
  uint8_t *input=nullptr; uint32_t allocSize=0, normalized=0;
  if(!dropNoOutput){
    allocSize = r.bytes + extra;
    input=static_cast<uint8_t *>(IOMalloc(allocSize));
    if(!input){IOLockUnlock(s->lock);r.decision="no-memory";return kNoMemory;}
    normalized = contract::normalize(r.data, r.bytes, input, allocSize, s->config, first);
    if(!normalized){IOLockUnlock(s->lock);IOFree(input,allocSize);r.decision="normalize-failed";return kBadData;}
    if(craRestart)sm8750video::hevc::craAsBla(r.data,r.bytes,input+extra);
  }
  auto *record=s->frames.accept(uint64_t(r.token),r.flags,false);
  if(!record){IOLockUnlock(s->lock);if(input)IOFree(input,allocSize);r.decision="credit-or-duplicate";return kBadState;}
  if(s->config.isHevc()){
    (void)s->hevcAccess.admit({hevcType,hevcPoc,nextDecodeOrder});
    s->hevcPoc=nextHevcPoc;
    s->hevcDecodeOrder=nextDecodeOrder;
  }
  if(!dropNoOutput)s->nativeInputSubmitted=true;
  record->completion.begin(r.flags,request,nowMs());
  const unsigned index=unsigned(record-s->frames.frames);s->inputs[index]={input,normalized,allocSize,0,0,dropNoOutput};
  s->frameDbufSent[index]=false;
  if(s->tiles){s->tile[index].at=r.at;memcpy(s->tile[index].canvas,r.canvas,16);s->tile[index].surface=canvas;canvas={};}
  // Successful admission keeps the session lock through reply publication so a worker failure cannot
  // settle an unpublished frame; error paths unlock themselves.
  baldur_video_vthost_frames_in=baldur_video_vthost_frames_in+1;return 0;
}
// A dfrm, or in a tile session a dtil with its canvas, the one surface the message carries.
int queue(Session *s,const uint8_t *m,uint32_t n,uint64_t request,contract::InputReport &r,bool tile,const uint32_t *ids,unsigned surfaces){
  if(tile!=s->tiles||!contract::inputRequest(m,n,r,&s->config,tile))return kBadData;
  sm8750video::vtsurface::Caller canvas;
  if(tile&&(surfaces!=1||!ids||!sm8750video::vtsurface::resolve(s->client->task,ids[0],canvas)||
            !contract::placement(canvas.layout,s->config.pixelFormat(),s->config.s.width,s->config.s.height,r.at))){
    sm8750video::vtsurface::release(canvas);r.decision="tile-canvas";return kBadData;
  }
  const int rc=admit(s,request,r,canvas);
  sm8750video::vtsurface::release(canvas);
  if(!rc&&tile&&s->frames.accepted==1){
    const auto &v=s->tile[unsigned(s->frames.find(uint64_t(r.token))-s->frames.frames)].surface.layout;
    baldur_video_log("vt: dtil first canvas session %u format %08x %llux%llu bytes %llu crop %ux%u at %u,%u",s->native,v.format,
          (unsigned long long)v.plane[0].width,(unsigned long long)v.plane[0].height,(unsigned long long)v.size,r.at.width,r.at.height,r.at.dx,r.at.dy);
  }
  return rc;
}
void inventory(Client *c,const Header &h) {
  Plist *p=new Plist();if(!p){status(c,h,kNoMemory);return;}uint8_t b[4096];int entries[sm8750video::caps::kCodecCount]={};
  const bool ready=baldur_video_native_ready();
  unsigned n=0;
  if(h.type==cc("decs")&&ready){
    for(unsigned i=0;i<sm8750video::caps::kCodecCount;++i)
      entries[n++]=contract::inventoryEntry(*p,sm8750video::caps::kCodecs[i]);
  } else if(h.type==cc("encs")&&ready){
    n=baldur_video_vtenc_inventory(p,entries,sizeof(entries)/sizeof(entries[0]));
  }
  const int list=p->array(entries,n);
  Writer w(b,sizeof b);w.header(h.type,FlagReply,h.uuid,h.request);w.plist(h.type==cc("decs")?cc(",dec"):cc(",enc"),*p,list);w.u32(cc(",ver"),6);send(c,w,b);delete p;
  baldur_video_log("vt: inventory version6 avc1 hvc1 vp09 av01 ready %u count %u rating400 (pid %d)",unsigned(ready),n,c->pid);
}
void capabilities(Client *c,const Header &h,const uint8_t *m,uint32_t n){
  int32_t codec=0,version=0;
  const sm8750video::caps::CodecCaps *ccaps = paramS32(m,n,cc(",cod"),codec) ? sm8750video::caps::findByFourcc(uint32_t(codec)) : nullptr;
  const bool supported=ccaps&&paramS32(m,n,cc(",ver"),version)&&version==6&&baldur_video_native_ready();
  if(!supported){status(c,h,kUnsupported);return;}
  Plist *p=new Plist();if(!p){status(c,h,kNoMemory);return;}uint8_t b[2048];
  const int root=contract::capabilities(*p,*ccaps);Writer w(b,sizeof b);
  w.header(h.type,FlagReply,h.uuid,h.request);w.s32(cc(",err"),0);w.u32(cc(",ver"),6);w.plist(cc(",dca"),*p,root);send(c,w,b);delete p;
  baldur_video_log("vt: dcap codec %08x version6 maxLevel %u maxBits %u (pid %d)",
        uint32_t(codec),ccaps->maxLevel,ccaps->maxBitDepth,c->pid);
}
void properties(Client *c,const Header &h,bool value) {
  Plist *p=new Plist();if(!p){status(c,h,kNoMemory);return;}uint8_t b[512];int root;
  if(value){
    Session *s=find(c,h.uuid);bool hardware=false;
    if(s){IOLockLock(s->lock);hardware=s->started&&!s->stopping;IOLockUnlock(s->lock);}
    root=p->boolean(hardware);
  }
  else{
    const int keys[]={p->string("PropertyType"),p->string("ReadWriteStatus")};const int values[]={p->string("Boolean"),p->string("ReadOnly")};
    const int name=p->string("UsingHardwareAcceleratedVideoDecoder"),type=p->dict(keys,values,2);root=p->dict(&name,&type,1);
  }
  Writer w(b,sizeof b);w.header(h.type,FlagReply,h.uuid,h.request);w.s32(cc(",err"),0);w.plist(value?cc(",val"):cc(",sup"),*p,root);send(c,w,b);delete p;
}
}
extern "C" {
bool baldur_video_vthost_available(void){return baldur_video_native_ready();}
void *baldur_video_vthost_client_open(void *transport,bool (*sendFn)(void *,const uint8_t *,uint32_t),task_t task,int pid) {
  Client *c=new Client();if(!c)return nullptr;c->lock=IOLockAlloc();if(!c->lock){delete c;return nullptr;}
  c->transport=transport;c->send=sendFn;c->task=task;c->pid=pid;return c;
}
void baldur_video_vthost_client_close(void *host){Client *c=static_cast<Client *>(host);if(!c)return;for(void *&e:c->encoders)baldur_video_vtenc_destroy(&e);for(Session *&s:c->sessions){destroy(s);s=nullptr;}IOLockFree(c->lock);delete c;}
int baldur_video_vthost_message(void *host,const uint8_t *m,uint32_t n,const uint32_t *ids,unsigned surfaces) {
  Client *c=static_cast<Client *>(host);Header h;if(!c||!m||n>contract::kMaxMessageBytes||!header(m,n,h))return -1;
  if(h.type==cc("dcan")){
    baldur_video_log("vt: dcan received request %llu pid %d bytes %u flags %u",h.request,c->pid,n,h.flags);
    if(h.flags!=FlagRequest&&h.flags!=0){
      baldur_video_log("vt: dcan request %llu pid %d decision message-flags status -1 transport-rejected 1 no-answer 1",h.request,c->pid);
      return -1;
    }
  }
  if(!contract::message(m,n)){
    if(h.type==cc("dcan"))baldur_video_log("vt: dcan request %llu pid %d decision message-layout status -1 transport-rejected 1 no-answer 1",h.request,c->pid);
    return -1;
  }
  if(sm8750video::vtenc::isEncoderMessage(h.type)){
    const sm8750video::vtenc::HostCallbacks cb{c->transport,c->send,c->task,c->pid};
    IOLockLock(c->lock);
    void *none=nullptr,**slot=&none;
    for(void *&e:c->encoders)if(e&&baldur_video_vtenc_owns(e,h.uuid)){slot=&e;break;}
    if(slot==&none&&h.type==cc("+enc")){
      for(void *&e:c->encoders)if(!e){slot=&e;break;}
      if(slot==&none){status(c,h,kEncoderNotAvailableNow);IOLockUnlock(c->lock);return 0;}
    }
    const int rc=baldur_video_vtenc_message(slot,&cb,m,n,ids,surfaces);
    IOLockUnlock(c->lock);
    return rc;
  }
  Session *s=nullptr;
  if(h.flags==FlagGuestReply){
    IOLockLock(c->lock);s=find(c,h.uuid);IOLockUnlock(c->lock);
    if(!s)return -1;
    IOLockLock(s->lock);const bool expected=s->guest.matches(h.request,h.type)&&!s->guest.expired(nowMs())&&!s->stopping;IOLockUnlock(s->lock);
    if(!expected&&!baldurvideo::gFix)return -1;
    int32_t error=0;paramS32(m,n,cc(",err"),error);Param uuid;bool hasSurface=false;
    if(h.type==cc("Dbuf")&&!error){
      hasSurface=surfaces==1&&param(m,n,cc(",uui"),uuid)&&uuid.type==cc("=uui")&&uuid.size==16;
      if(!hasSurface)error=kDecodeError;
    }
    bool woke=false;
    IOLockLock(s->lock);
    if(s->guest.matches(h.request,h.type)&&!s->guest.expired(nowMs())&&!s->stopping){s->replyError=error;s->replyHasSurface=hasSurface;if(hasSurface){s->replySurfaceID=ids[0];memcpy(s->replyUuid,uuid.value,16);}s->guest.reply(h.request,h.type);woke=true;}
    // An answer that is owed is taken even when nobody waits for it any more.
    const bool owed=s->owed.take(h.request,h.type);
    if(owed&&!s->owed.count)IOLockWakeup(s->lock,&s->owed,false);
    IOLockUnlock(s->lock);
    if(woke)baldur_video_native_wake();
    return owed||!baldurvideo::gFix?0:-1;
  }
  const bool sample=h.type==cc("dfrm")||h.type==cc("dtil");
  const bool fragment=(h.flags==FlagFragment&&sample);
  if(!fragment&&h.flags!=FlagRequest&&h.flags!=0){
    if(sample)
      baldur_video_log("vt: dfrm rejected pid %d request %llu flags %u decision message-flags status %d",c->pid,h.request,h.flags,kBadData);
    return kBadData;
  }
  IOLockLock(c->lock);
  s=find(c,h.uuid);const bool owned=s!=nullptr;
  if(h.type==cc("decs")||h.type==cc("encs"))inventory(c,h);
  else if(h.type==cc("dcap"))capabilities(c,h,m,n);
  else if(h.type==cc("+dec")){
    int32_t codec=0;
    const sm8750video::caps::CodecCaps *ccaps = paramS32(m,n,cc(",cod"),codec) ? sm8750video::caps::findByFourcc(uint32_t(codec)) : nullptr;
    Session **slot=nullptr;
    for(Session *&e:c->sessions)if(!e){slot=&e;break;}
    if(owned||!ccaps)status(c,h,kUnsupported);
    else if(!slot)status(c,h,kNotAvailableNow);
    else{
      s=new Session();if(s)s->lock=IOLockAlloc();
      if(!s||!s->lock){delete s;status(c,h,kNoMemory);}
      else{
        s->selectedCodec=uint32_t(codec);s->client=c;memcpy(s->uuid,h.uuid,16);*slot=s;baldur_video_vthost_sessions=baldur_video_vthost_sessions+1;
        Plist *p=new Plist();if(!p)status(c,h,kNoMemory);else{
          uint8_t b[320];const int key=p->string("VTHostBuildVersion"),value=p->string("BaldurVideo AVC HEVC VP9 AV1");const int info=p->dict(&key,&value,1);
          Writer w(b,sizeof b);w.header(h.type,FlagReply,h.uuid,h.request);w.s32(cc(",err"),0);w.u32(cc(",ver"),6);w.plist(cc(",hin"),*p,info);send(c,w,b);delete p;
        }
        baldur_video_log("vt: +dec selected %s codec %08x pid %d",ccaps->vtId,uint32_t(codec),c->pid);
        baldur_video_log("vt: session-client per-copy invalidate56 release1 no-address-cache");
        baldur_video_log("vt: reply-window4 credits8 software-finish no-EOS");
      }
    }
  }else if(!owned){
    if(sample){
      baldur_video_log("vt: %c%c%c%c rejected pid %d request %llu decision unowned-session status %d",
        int(h.type>>24),int((h.type>>16)&255),int((h.type>>8)&255),int(h.type&255),c->pid,h.request,kBadState);
      IOLockUnlock(c->lock);return kBadState;
    } // guest transport-error path retires its frame
    const bool sent=(h.flags&FlagRequest)?status(c,h,kBadState):false;
    if(h.type==cc("dcan"))baldur_video_log("vt: dcan request %llu pid %d decision uuid-session status %d can-absent 1 transport %u",h.request,c->pid,kBadState,unsigned(sent));
  }
  else switch(h.type){
    case cc("dsta"):case cc("dsts"):status(c,h,start(s,h,m,n,h.type==cc("dsts")));break;
    case cc("dcan"):{
      sm8750video::codec::Config *candidate=new sm8750video::codec::Config();
      contract::FormatReport r;const bool valid=candidate&&descriptor(c,h,m,n,r,candidate);
      IOLockLock(s->lock);const bool active=s->started&&!s->stopping;IOLockUnlock(s->lock);
      const bool can=active&&valid&&s->config.sameFormat(*candidate);delete candidate;uint8_t b[128];Writer w(b,sizeof b);w.header(h.type,FlagReply,h.uuid,h.request);w.s32(cc(",err"),0);w.s32(cc(",can"),can?1:0);
      const bool sent=send(c,w,b);
      baldur_video_log("vt: dcan request %llu pid %d active %u decision %s status 0 ,can %u transport %u side-effect-free 1",h.request,c->pid,unsigned(active),active?r.decision:"inactive-session",unsigned(can),unsigned(sent));
      baldur_video_log("vt: dcan ,can %u side-effect-free 1",unsigned(can));break;
    }
    case cc("dfrm"):case cc("dtil"):{
      auto allocFn=[](uint32_t sz)->void*{return IOMalloc(sz);};
      auto freeFn=[](void *p,uint32_t sz){IOFree(p,sz);};
      if(fragment){
        IOLockLock(s->lock);
        const bool acceptFrag=s->started&&!s->stopping&&!s->firstError&&!s->finishWanted;
        IOLockUnlock(s->lock);
        if(!acceptFrag){
          s->frag.reset(freeFn);
          baldur_video_log("vt: dfrm fragment rejected pid %d decision session-state status %d",c->pid,kBadState);
          IOLockUnlock(c->lock);return kBadState;
        }
        const int frc=s->frag.push(m,n,false,allocFn,freeFn);
        if(frc){
          baldur_video_log("vt: dfrm fragment rejected pid %d bytes %u decision fragment-layout status %d",c->pid,n,frc);
          IOLockUnlock(c->lock);return frc;
        }
        break;
      }
      const uint8_t *msg=m;uint32_t msgLen=n;bool usedFrag=false;
      if(s->frag.active()){
        IOLockLock(s->lock);
        const bool acceptFrag=s->started&&!s->stopping&&!s->firstError&&!s->finishWanted;
        IOLockUnlock(s->lock);
        if(!acceptFrag){
          s->frag.reset(freeFn);
          baldur_video_log("vt: dfrm final fragment rejected pid %d request %llu decision session-state status %d",c->pid,h.request,kBadState);
          IOLockUnlock(c->lock);return kBadState;
        }
        const int frc=s->frag.push(m,n,true,allocFn,freeFn);
        if(frc){
          baldur_video_log("vt: dfrm final fragment rejected pid %d request %llu bytes %u decision fragment-final status %d",c->pid,h.request,n,frc);
          IOLockUnlock(c->lock);return frc;
        }
        msg=s->frag.buf;msgLen=s->frag.totalBytes();usedFrag=true;
      }
      contract::InputReport r;const int error=queue(s,msg,msgLen,h.request,r,h.type==cc("dtil"),ids,surfaces);
      // A rejected request belongs to Apple's immediate error completion path (a dtil's at 26C5035r 0x196e12f04).
      // Returning an error and later sending Demt or TDem would complete it twice.
      if(error){
        if(usedFrag)s->frag.reset(freeFn);
        baldur_video_log("vt: %s rejected pid %d request %llu token %lld flags %u bytes %u decision %s status %d",
          s->tiles?"dtil":"dfrm",c->pid,h.request,(long long)r.token,r.flags,r.bytes,r.decision,error);
        IOLockUnlock(c->lock);return error;
      }
      auto *f=s->frames.find(uint64_t(r.token));
      const bool synchronous=!(r.flags&1);
      const bool deferred=synchronous||!s->frames.replyReady()||s->frames.nextAdmission()!=f;
      bool sent=false;
      if(!synchronous){
        if(deferred){
          auto &in=s->inputs[unsigned(f-s->frames.frames)];in.reply=h.request;in.deadline=nowMs()+900;
        }else sent=answerAdmission(s,*f,h.request);
      }
      IOLockUnlock(s->lock);
      if(usedFrag)s->frag.reset(freeFn);
      baldur_video_native_wake();
      if(!deferred&&!sent){IOLockUnlock(c->lock);return kDecodeError;}
      break;
    }
    case cc("dfin"):case cc("dtfi"):{
      s->frag.reset([](void *p,uint32_t sz){IOFree(p,sz);});
      IOLockLock(s->lock);
      const auto decision=sm8750video::stream::finishDecision(s->started,s->invalidating||s->invalidatePending,s->firstError!=0,
        s->workerRunning,s->stopping,s->finishWanted);
      const bool schedule=decision==sm8750video::stream::FinishDecision::Schedule;
      if(schedule){s->finishWanted=true;s->finishRequest=h.request;s->finishType=h.type;}
      IOLockUnlock(s->lock);
      if(schedule)baldur_video_native_wake();
      if(!schedule)status(c,h,decision==sm8750video::stream::FinishDecision::Failed?kDecodeError:kBadState);break;
    }
    case cc("dinv"):
      if(!baldurvideo::gFix){teardown(s);status(c,h,s->closeError?kDecodeError:0);break;}
      s->frag.reset([](void *p,uint32_t sz){IOFree(p,sz);});
      {
        IOLockLock(s->lock);s->stopping=true;const bool again=s->invalidatePending,later=!again&&s->workerRunning;
        if(later){s->invalidatePending=true;s->invalidateRequest=h.request;}
        IOLockUnlock(s->lock);
        if(!later&&(!again||h.request!=s->invalidateRequest))status(c,h,again?kBadState:s->closeError?kDecodeError:0);   // the same one twice: one answer
      }
      baldur_video_native_wake();break;
    case cc("-dec"):for(Session *&e:c->sessions)if(e==s)e=nullptr;destroy(s);break;
    case cc("dsup"):properties(c,h,false);break;
    case cc("dcop"):{Param p;char key[96]="";if(param(m,n,cc(",key"),p)&&plistString(p.value,p.size,key,sizeof key)&&!strcmp(key,"UsingHardwareAcceleratedVideoDecoder"))properties(c,h,true);else status(c,h,-12900);break;}
    case cc("dset"):case cc("dmul"):status(c,h,-12900);break;
    default:baldur_video_vthost_unknown=baldur_video_vthost_unknown+1;baldur_video_vthost_last_unknown=h.type;if(h.flags&FlagRequest)status(c,h,-12900);break;
  }
  IOLockUnlock(c->lock);return 0;
}
#ifdef KERNEL
IOService **baldur_video_surface_root_slot(void) {
  static IOService *gSurfaceRoot = nullptr;
  return &gSurfaceRoot;
}
#endif
void baldur_video_vt_release_surface_root(void) {
  sm8750video::vtsurface::releaseSurfaceRoot();
}
}

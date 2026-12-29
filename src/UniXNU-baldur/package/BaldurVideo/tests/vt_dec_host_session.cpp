// SPDX-License-Identifier: BSD-2-Clause-Patent
// Copyright (c) 2026 OnePlus Pad 2 Pro macOS Port Contributors.
// vt/Sm8750VideoVTHost.cpp against a guest that keeps the books VideoToolbox keeps: VTDecompressionSessionInvalidate sends dinv,
// drops the decoder's session on the answer, and then waits without a limit until every asynchronous frame has completed, which
// takes a Demt that arrives while the session is still there. A frame left over hangs the caller's thread. All with baldur-video-fix=1, and
// once without it: the hang as it was.
#include <cassert>
#include <csignal>
#include <cstdio>
#include <functional>
#include <map>
#include <set>
#include "EncHostFixture.h"
#include "vt/Sm8750VideoNative.h"
#include "vt/Sm8750VideoVTCallerSurface.h"
#include "vt/Sm8750VideoVTEncHost.h"
#include "HEVCFixture.h"
#include "VideoFixture.h"
using namespace vtwire;

extern "C" {
void *baldur_video_vthost_client_open(void *transport, bool (*send)(void *, const uint8_t *, uint32_t), task_t task, int pid);
void baldur_video_vthost_client_close(void *host);
int baldur_video_vthost_message(void *host, const uint8_t *m, uint32_t n, const uint32_t *surfaces, unsigned surfaceCount);
}

namespace {
struct Firmware {
  std::mutex lock;
  std::condition_variable event;
  uint32_t sequence = 0, session = 0;
  int error = 0;
  std::vector<uint64_t> submitted, ready;   // decoded without a picture to show
  // With books: the output buffers it was given, and a picture only if it holds one, as the real one.
  struct Raw { bool held = false, loaned = false; int slot = -1; };
  struct Picture { uint64_t token; bool damaged, keeps; unsigned pick; };     // keeps: the damaged one never takes a buffer (index ~0)
  bool books = false;
  std::vector<Raw> raws;
  std::vector<unsigned> order;              // of the buffers it holds
  std::vector<Picture> pictures;
  std::vector<std::vector<uint8_t>> units;  // what was submitted
  std::set<int> slots;
  int nextSlot = 0;
  std::vector<uint8_t> memory = std::vector<uint8_t>(147456, 0x80);
  void take(unsigned index, int slot) { assert(!raws[index].held && !raws[index].loaned); raws[index] = {true, false, slot}; order.push_back(index); }
  void change(const std::function<void()> &f)
  {
    { std::lock_guard<std::mutex> l(lock); f(); ++sequence; }
    event.notify_all();
  }
} firmware;

struct Guest {
  std::mutex lock;
  std::condition_variable event;
  void *host = nullptr;
  uint8_t uuid[16] = {7};
  uint64_t request = 100;
  std::vector<std::vector<uint8_t>> requests;          // the host's, not answered yet
  std::map<uint64_t, std::pair<int32_t, int32_t>> replies;   // by request: ,err ,inf
  std::map<int64_t, std::pair<int32_t, int32_t>> completed;  // by frame: ,err ,inf
  std::set<int64_t> inFlight;
  uint64_t invalidate = 0;
  unsigned refuse = 0;      // the queue is full for so many messages
  uint32_t surface = 0;     // the next one it gives for a Dbuf
  bool leaves = false;      // answers nothing more: dinv's answer need not wait for it

  Guest() { host = baldur_video_vthost_client_open(this, receive, this, 42); }
  ~Guest() { baldur_video_vthost_client_close(host); }

  static bool receive(void *self, const uint8_t *bytes, uint32_t size)
  {
    auto *g = static_cast<Guest *>(self);
    Header h;
    assert(header(bytes, size, h));
    {
      std::lock_guard<std::mutex> l(g->lock);
      if (g->refuse) { --g->refuse; return false; }
      if (h.flags == FlagReply) {
        int32_t error = 0, info = 0;
        paramS32(bytes, size, cc(",err"), error);
        paramS32(bytes, size, cc(",inf"), info);
        assert(g->replies.emplace(h.request, std::make_pair(error, info)).second);
        // From here a Demt finds no session: the frames still in flight would never complete.
        if (h.request == g->invalidate && baldurvideo::gFix && !g->leaves) assert(g->inFlight.empty() && g->requests.empty());
      } else if (h.flags == FlagHostRequest) {
        g->requests.emplace_back(bytes, bytes + size);
      }
    }
    g->event.notify_all();
    return true;
  }
  int send(const std::vector<uint8_t> &m) { return baldur_video_vthost_message(host, m.data(), uint32_t(m.size()), nullptr, 0); }
  std::vector<uint8_t> message(uint32_t type, const std::function<void(Writer &)> &body = nullptr)
  {
    std::vector<uint8_t> m(4096);
    Writer w(m.data(), uint32_t(m.size()));
    w.header(type, FlagRequest, uuid, ++request);
    if (body) body(w);
    assert(w.ok());
    m.resize(w.size());
    return m;
  }
  template <class F> void wait(F done)
  {
    std::unique_lock<std::mutex> l(lock);
    assert(event.wait_for(l, std::chrono::seconds(5), done));
  }
  int32_t call(uint32_t type, const std::function<void(Writer &)> &body = nullptr)
  {
    assert(send(message(type, body)) == 0);
    const uint64_t id = request;
    wait([&] { return replies.count(id); });
    return replies[id].first;
  }
  void waitRequests(size_t n) { wait([&] { return requests.size() == n; }); }
  // The oldest request, as VideoToolbox's receive thread takes it: a Demt completes its frame, then goes the answer. Twice: a guest that says it again.
  void answer(bool twice = false)
  {
    std::vector<uint8_t> m;
    Header h;
    {
      std::lock_guard<std::mutex> l(lock);
      m = requests.front();
      requests.erase(requests.begin());
      assert(header(m.data(), uint32_t(m.size()), h));
      if (h.type == cc("Demt")) {
        int64_t frame = 0;
        int32_t error = 0, info = 0;
        assert(paramS64(m.data(), uint32_t(m.size()), cc(",frm"), frame) && inFlight.erase(frame) == 1);
        paramS32(m.data(), uint32_t(m.size()), cc(",err"), error);
        paramS32(m.data(), uint32_t(m.size()), cc(",inf"), info);
        completed[frame] = {error, info};
      }
    }
    uint8_t reply[128];
    Writer w(reply, sizeof reply);
    w.header(h.type, FlagGuestReply, uuid, h.request);
    w.s32(cc(",err"), h.type == cc("Dbuf") ? -12904 : 0);
    assert(send({reply, reply + w.size()}) == 0);
    if (twice) assert(send({reply, reply + w.size()}) == -1);
  }
  void start()
  {
    using sm8750video::session::kAccessUnit;
    const uint8_t *sps = kAccessUnit + 4, *pps = kAccessUnit + 30;
    constexpr uint32_t kSps = 22, kPps = 5, kAvcc = 11 + kSps + kPps;
    std::vector<uint8_t> fds(86);
    put32(fds.data() + 4, cc("avc1"));
    put32(fds.data() + 32, (320u << 16) | 240u);
    uint8_t atom[8];
    put32(atom, 8 + kAvcc);
    put32(atom + 4, cc("avcC"));
    fds.insert(fds.end(), atom, atom + 8);
    fds.insert(fds.end(), {1, sps[1], sps[2], sps[3], 0xff, 0xe1, 0, uint8_t(kSps)});
    fds.insert(fds.end(), sps, sps + kSps);
    fds.insert(fds.end(), {1, 0, uint8_t(kPps)});
    fds.insert(fds.end(), pps, pps + kPps);
    put32(fds.data(), uint32_t(fds.size()));
    assert(call(cc("+dec"), [](Writer &w) { w.s32(cc(",cod"), int32_t(cc("avc1"))); }) == 0);
    assert(call(cc("dsta"), [&](Writer &w) { w.raw(cc(",fds"), cc("=fds"), fds.data(), uint32_t(fds.size())); }) == 0);
  }
  void startHevc(const std::vector<uint8_t> &hvcc)
  {
    std::vector<uint8_t> fds(86);
    put32(fds.data() + 4, cc("hvc1"));
    put32(fds.data() + 32, (1920u << 16) | 1080u);
    atom(fds, cc("hvcC"), hvcc);
    put32(fds.data(), uint32_t(fds.size()));
    assert(call(cc("+dec"), [](Writer &w) { w.s32(cc(",cod"), int32_t(cc("hvc1"))); }) == 0);
    assert(call(cc("dsta"), [&](Writer &w) { w.raw(cc(",fds"), cc("=fds"), fds.data(), uint32_t(fds.size())); }) == 0);
  }
  static void atom(std::vector<uint8_t> &out, uint32_t kind, const std::vector<uint8_t> &body)
  {
    uint8_t head[8];
    put32(head, 8 + uint32_t(body.size()));
    put32(head + 4, kind);
    out.insert(out.end(), head, head + 8);
    out.insert(out.end(), body.begin(), body.end());
  }
  // One HEVC access unit that asks for no picture; marked: with ResetDecoderBeforeDecoding (10), as the first sample after a jump has it.
  void decodeHevc(int64_t frame, const std::vector<uint8_t> &nal, bool marked)
  {
    std::vector<uint8_t> unit, body, sbuf;
    hevcfixture::append(unit, nal);
    if (marked) {
      const std::vector<uint8_t> yes = {'b', 'p', 'l', 'i', 's', 't', '0', '0', 9, 8, 0, 0, 0, 0, 0, 0, 1, 1, 0, 0, 0,
                                        0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 9};
      std::vector<uint8_t> pair, dict, satt;
      atom(pair, cc("idxk"), {10, 0});
      atom(pair, cc("bulv"), yes);
      atom(dict, cc("keyv"), pair);
      atom(satt, cc("dict"), dict);
      atom(body, cc("satt"), satt);
    }
    atom(body, cc("sdat"), unit);
    atom(sbuf, cc("sbuf"), body);
    { std::lock_guard<std::mutex> l(lock); inFlight.insert(frame); }
    assert(send(message(cc("dfrm"), [&](Writer &w) {
      w.s64(cc(",frm"), frame);
      w.u32(cc(",dfl"), 3);
      w.raw(cc(",sbf"), cc("=sbf"), sbuf.data(), uint32_t(sbuf.size()));
    })) == 0);
  }
  // The oldest request once more, a Dbuf with a surface.
  void give()
  {
    std::vector<uint8_t> m;
    Header h;
    {
      std::lock_guard<std::mutex> l(lock);
      m = requests.front();
      assert(header(m.data(), uint32_t(m.size()), h) && h.type == cc("Dbuf"));
      requests.erase(requests.begin());
    }
    uint8_t reply[160];
    const uint8_t name[16] = {1, 2, 3};
    const uint32_t id = ++surface;
    Writer w(reply, sizeof reply);
    w.header(h.type, FlagGuestReply, uuid, h.request);
    w.s32(cc(",err"), 0);
    w.raw(cc(",uui"), cc("=uui"), name, 16);
    assert(w.ok() && baldur_video_vthost_message(host, reply, w.size(), &id, 1) == 0);
  }
  // Asynchronous frames (,dfl 1), or 3 for one that shows no picture.
  uint64_t decode(int64_t frame, uint32_t flags = 1)
  {
    const uint8_t *idr = sm8750video::session::kAccessUnit + 38;
    const uint32_t bytes = uint32_t(sizeof sm8750video::session::kAccessUnit) - 38;
    std::vector<uint8_t> sbuf(20);
    put32(sbuf.data(), 20 + bytes);
    put32(sbuf.data() + 4, cc("sbuf"));
    put32(sbuf.data() + 8, 12 + bytes);
    put32(sbuf.data() + 12, cc("sdat"));
    put32(sbuf.data() + 16, bytes);
    sbuf.insert(sbuf.end(), idr, idr + bytes);
    { std::lock_guard<std::mutex> l(lock); inFlight.insert(frame); }
    assert(send(message(cc("dfrm"), [&](Writer &w) {
      w.s64(cc(",frm"), frame);
      w.u32(cc(",dfl"), flags);
      w.raw(cc(",sbf"), cc("=sbf"), sbuf.data(), uint32_t(sbuf.size()));
    })) == 0);
    return request;
  }
  void sendInvalidate()
  {
    const auto m = message(cc("dinv"));
    invalidate = request;
    assert(send(m) == 0);
  }
  bool invalidated() { std::lock_guard<std::mutex> l(lock); return replies.count(invalidate); }
  // Answers what the host still asks until it answers dinv.
  int32_t invalidateAnswer()
  {
    for (;;) {
      wait([&] { return replies.count(invalidate) || !requests.empty(); });
      if (invalidated()) return replies[invalidate].first;
      answer();
    }
  }
};

constexpr std::pair<int32_t, int32_t> kDropped = {0, 3}, kFailed = {-12911, 3};

// Three frames in the firmware and a Dbuf the guest has not answered.
void framesInFirmware()
{
  Guest g;
  g.start();
  for (int64_t f = 1; f <= 3; ++f) g.decode(f);
  g.waitRequests(1);
  g.sendInvalidate();
  assert(g.invalidateAnswer() == 0);
  assert(g.completed.size() == 3);
  for (int64_t f = 1; f <= 3; ++f) assert(g.completed[f] == kDropped);
}

// A frame's own Demt is on its way: it is not repeated, and dinv is not answered before the guest has taken it.
void completionInFlight()
{
  Guest g;
  g.start();
  g.decode(1, 3);
  firmware.change([] { firmware.ready.push_back(1); });
  g.waitRequests(1);
  g.sendInvalidate();
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  assert(!g.invalidated());
  assert(g.invalidateAnswer() == 0);
  assert(g.completed.size() == 1 && g.completed[1] == kDropped);
}

// The fifth dfrm's reply is held back until an earlier frame has completed: the caller's thread is still inside it. A decoder
// that fails first completes each frame with the error, and takes the answers to those Demts.
void heldAdmission(bool failed)
{
  Guest g;
  g.start();
  uint64_t held = 0;
  for (int64_t f = 1; f <= 5; ++f) held = g.decode(f);
  g.waitRequests(1);
  assert(!g.replies.count(held));
  if (failed) {
    firmware.change([] { firmware.error = -5; });
    g.waitRequests(6);
  }
  g.sendInvalidate();
  assert(g.invalidateAnswer() == 0);
  assert(g.replies.at(held) == std::make_pair(0, 1) && g.completed.size() == 5);
  for (int64_t f = 1; f <= 5; ++f) assert(g.completed[f] == (failed ? kFailed : kDropped));
}

// Without the word: dinv is answered at once, and the three frames would wait for ever.
void before()
{
  Guest g;
  g.start();
  for (int64_t f = 1; f <= 3; ++f) g.decode(f);
  g.waitRequests(1);
  g.sendInvalidate();
  g.wait([&] { return g.replies.count(g.invalidate); });
  assert(g.replies[g.invalidate].first == 0 && g.completed.empty() && g.inFlight.size() == 3);
}

// The same answer twice counts once: dinv still waits for the other frames.
void answerTwice()
{
  Guest g;
  g.start();
  for (int64_t f = 1; f <= 2; ++f) g.decode(f);
  g.waitRequests(1);
  g.sendInvalidate();
  g.waitRequests(3);
  g.answer(true);
  g.answer(true);
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  assert(!g.invalidated());
  assert(g.invalidateAnswer() == 0 && g.completed.size() == 2);
}

// A guest that answers nothing more: dinv is answered all the same, after two seconds here (ten in the driver).
void silentGuest()
{
  Guest g;
  g.start();
  g.decode(1);
  g.waitRequests(1);
  { std::lock_guard<std::mutex> l(g.lock); g.leaves = true; }
  const auto began = std::chrono::steady_clock::now();
  g.sendInvalidate();
  g.wait([&] { return g.replies.count(g.invalidate); });
  const auto took = std::chrono::steady_clock::now() - began;
  assert(took > std::chrono::milliseconds(1900) && took < std::chrono::milliseconds(3000));
}

// The queue is full while the session ends: no completion and no answer is lost.
void fullQueue()
{
  Guest g;
  g.start();
  for (int64_t f = 1; f <= 3; ++f) g.decode(f);
  g.waitRequests(1);
  { std::lock_guard<std::mutex> l(g.lock); g.refuse = 7; }
  g.sendInvalidate();
  assert(g.invalidateAnswer() == 0 && g.completed.size() == 3);
}

// The same while a dfrm's reply is held back: that reply arrives as well, and its frame completes.
void fullQueueHeldAdmission()
{
  Guest g;
  g.start();
  uint64_t held = 0;
  for (int64_t f = 1; f <= 5; ++f) held = g.decode(f);
  g.waitRequests(1);
  { std::lock_guard<std::mutex> l(g.lock); g.refuse = 3; }
  g.sendInvalidate();
  assert(g.invalidateAnswer() == 0);
  assert(g.replies.at(held) == std::make_pair(0, 1) && g.completed.size() == 5);
}

// The session is dropped (-dec) while dinv waits for the guest: dinv is answered, and nobody waits two seconds. A second dinv is refused.
void droppedWhileWaiting()
{
  Guest g;
  g.start();
  g.decode(1);
  g.waitRequests(1);
  { std::lock_guard<std::mutex> l(g.lock); g.leaves = true; }
  g.sendInvalidate();
  const auto again = g.message(cc("dinv"));
  const uint64_t second = g.request;
  assert(g.send(again) == 0);
  g.wait([&] { return g.replies.count(second); });
  assert(g.replies[second].first == -12903 && !g.invalidated());
  g.request = g.invalidate - 1;                 // the first one once more, with its own number: no answer of its own
  assert(g.send(g.message(cc("dinv"))) == 0 && !g.invalidated());
  g.request = second;
  const auto began = std::chrono::steady_clock::now();
  assert(g.send(g.message(cc("-dec"))) == 0);
  assert(g.invalidated() && std::chrono::steady_clock::now() - began < std::chrono::milliseconds(500));
}

// What the firmware is given at each level: a CRA stays a CRA; only with baldur-video-fix=3, and only with the mark of a jump, it starts a new
// sequence (BLA_W_LP), and the picture that leans on what was before it is left out. Everything after it goes there as it came.
void jumps()
{
  const hevcfixture::Fixture film;
  for (unsigned level = 0; level <= 3; ++level) {
    baldurvideo::gFix = level >= 1, baldurvideo::gRoom = level >= 2, baldurvideo::gJump = level >= 3;
    Guest g;
    g.startHevc(film.hvcc);
    const struct { uint8_t type, poc; bool marked; uint8_t sent; } pictures[] = {
        {19, 0, false, 19}, {21, 8, false, 21}, {9, 4, false, 9}, {21, 40, true, uint8_t(level == 3 ? 16 : 21)}, {9, 36, false, uint8_t(level == 3 ? 0 : 9)},
        {1, 44, false, 1}, {21, 52, false, 21}, {9, 48, false, 9}};
    int64_t frame = 0;
    size_t sent = 0;
    for (const auto &p : pictures) {
      g.decodeHevc(frame, film.slice(p.type, p.type < 16 ? 1 : 2, 0, 0, 1, p.poc), p.marked);
      if (p.sent) {
        std::vector<uint8_t> unit;
        {
          std::unique_lock<std::mutex> l(firmware.lock);       // submit's own signal: the guest hears nothing of it
          assert(firmware.event.wait_for(l, std::chrono::seconds(5), [&] { return firmware.units.size() == sent + 1; }));
          unit = firmware.units[sent++];
        }
        const auto original = film.slice(p.type, p.type < 16 ? 1 : 2, 0, 0, 1, p.poc);
        assert(unit.size() >= original.size() + 4 && (sent == 1 || unit.size() == original.size() + 4));
        const uint8_t *nal = unit.data() + unit.size() - original.size();
        assert((nal[0] >> 1 & 63) == p.sent && std::equal(original.begin() + 1, original.end(), nal + 1));
        firmware.change([&] { firmware.ready.push_back(uint64_t(frame)); });
      }
      g.waitRequests(1);
      g.answer();
      assert(g.completed.at(frame).first == 0);
      ++frame;
    }
    std::lock_guard<std::mutex> l(firmware.lock);
    assert(firmware.units.size() == sent);
  }
  baldurvideo::gFix = true, baldurvideo::gRoom = baldurvideo::gJump = false;
}

// Films with damaged pictures, frames that show nothing and surfaces the guest has not got, in any order. The firmware model decodes only into a
// buffer it holds: a surface that is counted and is not there stops the film. Every frame completes, none is left over and the session goes on.
void damagedPictures(bool word)
{
  baldurvideo::gJump = word;
  firmware.books = true;
  IOMemoryDescriptor::physical = true;
  for (uint32_t seed = 1; seed <= (word ? 400u : 1u); ++seed) {
    uint32_t random = seed * 2654435761u;
    const auto one = [&](uint32_t in) { random = random * 1103515245u + 12345u; return word && (random >> 16) % in == 0; };
    Guest g;
    g.start();
    const int64_t frames = 40;
    int64_t sent = 0, shown = 0;              // frames count from 0: that is a number too
    std::map<int64_t, bool> damaged, hidden;
    const auto done = [&] { std::lock_guard<std::mutex> l(g.lock); return int64_t(g.completed.size()); };
    const auto began = std::chrono::steady_clock::now();
    while (done() < frames) {
      assert(std::chrono::steady_clock::now() - began < std::chrono::seconds(4));     // the film stands still
      if (sent < frames && sent - done() < 4) {
        hidden[sent] = one(9);
        g.decode(sent, hidden[sent] ? 3 : 1);
        ++sent;
      }
      firmware.change([&] {
        while (shown < int64_t(firmware.submitted.size())) {
          const uint64_t token = firmware.submitted[size_t(shown++)];
          damaged[int64_t(token)] = one(5);        // a hidden one can be whole as well
          firmware.pictures.push_back({token, damaged[int64_t(token)], one(3), one(2) ? random >> 20 : 0});
        }
      });
      bool any = false, surface = false;
      {
        std::unique_lock<std::mutex> l(g.lock);
        any = g.event.wait_for(l, std::chrono::milliseconds(2), [&] { return !g.requests.empty(); });
        Header h;
        if (any) assert(header(g.requests.front().data(), uint32_t(g.requests.front().size()), h)), surface = h.type == cc("Dbuf");
      }
      if (any && surface && !one(6)) g.give();
      else if (any) g.answer();
    }
    // A picture that had to be copied and whose second surface the guest has not got either fails alone; a damaged one is no error.
    for (int64_t f = 0; f < frames; ++f) assert(!(damaged[f] || hidden[f]) || g.completed[f].first == 0);
    g.sendInvalidate();
    assert(g.invalidateAnswer() == 0);
    assert(g.send(g.message(cc("-dec"))) == 0);
    std::lock_guard<std::mutex> l(firmware.lock);
    assert(firmware.pictures.empty());
  }
  firmware.books = false;
  IOMemoryDescriptor::physical = false;
  baldurvideo::gJump = false;
}

void nothingInFlight()
{
  Guest g;
  g.start();
  g.sendInvalidate();
  assert(g.invalidateAnswer() == 0 && g.completed.empty());
  assert(g.send(g.message(cc("-dec"))) == 0);
}
} // namespace

namespace sm8750video { namespace vtsurface {
// 320x240 in 420v, as the decoder writes it.
struct Surface : OSObject {
  std::vector<uint8_t> bytes = std::vector<uint8_t>(147456);
  IOMemoryDescriptor memory;
  Surface() { memory.addr = bytes.data(); memory.len = bytes.size(); }
};
OSObject *rootLookupSurface(OSObject *, uint32_t, task_t) { return firmware.books ? new Surface() : nullptr; }
IOMemoryDescriptor *surfaceMemory(const OSObject *s) { return const_cast<IOMemoryDescriptor *>(&static_cast<const Surface *>(s)->memory); }
uint64_t surfaceAllocOffset(const OSObject *) { return 0; }
uint64_t surfaceAllocSize(const OSObject *) { return 147456; }
uint32_t surfacePixelFormat(const OSObject *) { return cc("420v"); }
uint32_t surfacePlaneCount(const OSObject *) { return 2; }
uint64_t surfacePlaneWidth(const OSObject *, uint32_t p) { return p ? 160 : 320; }
uint64_t surfacePlaneHeight(const OSObject *, uint32_t p) { return p ? 120 : 240; }
uint64_t surfacePlaneOffset(const OSObject *, uint32_t p) { return p ? 98304 : 0; }
uint64_t surfacePlaneBytesPerRow(const OSObject *, uint32_t) { return 384; }
uint8_t surfacePlaneCompression(const OSObject *, uint32_t) { return 0; }
IOReturn deviceLockSurface(OSObject *, uint32_t) { return kIOReturnSuccess; }
IOReturn deviceUnlockSurface(OSObject *, uint32_t) { return kIOReturnSuccess; }
} }

extern "C" {
int arm_aperture_contains_pa(unsigned long long) { return 0; }
boolean_t pmap_valid_address(uint64_t) { return firmware.books; }
vm_offset_t phystokv_range(uint64_t pa, vm_size_t *) { return vm_offset_t(pa); }
unsigned baldur_video_vtenc_inventory(Plist *, int *, unsigned) { return 0; }
int baldur_video_vtenc_message(void **, const sm8750video::vtenc::HostCallbacks *, const uint8_t *, uint32_t, const uint32_t *,
                              unsigned) { return -1; }
void baldur_video_vtenc_destroy(void **) {}
bool baldur_video_vtenc_owns(const void *, const uint8_t *) { return false; }

bool baldur_video_native_ready(void) { return true; }
int baldur_video_native_open(uint32_t *session)
{
  std::lock_guard<std::mutex> l(firmware.lock);
  assert(!firmware.session);
  firmware.error = 0;
  firmware.submitted.clear();
  firmware.ready.clear();
  firmware.raws.assign(8, {});
  firmware.order.clear();
  firmware.pictures.clear();
  firmware.units.clear();
  firmware.slots.clear();
  *session = firmware.session = 1;
  return 0;
}
int baldur_video_native_prepare(uint32_t, const sm8750video::codec::Config *) { return 0; }
int baldur_video_native_submit(uint32_t, const uint8_t *bytes, uint32_t size, uint64_t token, const sm8750video::codec::Config *)
{
  std::lock_guard<std::mutex> l(firmware.lock);
  firmware.units.emplace_back(bytes, bytes + size);
  firmware.submitted.push_back(token);
  firmware.event.notify_all();
  return 0;
}
int baldur_video_native_poll(uint32_t, sm8750video::native::Frame *frame)
{
  std::lock_guard<std::mutex> l(firmware.lock);
  if (firmware.error) return firmware.error;
  if (firmware.books) {
    if (frame->hasFrame() || firmware.pictures.empty()) return 1;
    const auto picture = firmware.pictures.front();
    if (!(picture.damaged && picture.keeps) && firmware.order.empty()) return 1;
    firmware.pictures.erase(firmware.pictures.begin());
    frame->token = picture.token;
    frame->noOutput = picture.damaged;
    if (picture.damaged && picture.keeps) return 0;
    const auto taken = firmware.order.begin() + picture.pick % firmware.order.size();   // any of those it holds
    frame->index = *taken;
    firmware.order.erase(taken);
    auto &raw = firmware.raws[frame->index];
    raw.held = false, raw.loaned = true;
    frame->zeroCopySlot = raw.slot;
    if (raw.slot < 0 && !picture.damaged) {
      auto *memory = new IOMemoryDescriptor();
      memory->addr = firmware.memory.data(), memory->len = firmware.memory.size();
      frame->memory = memory, frame->cpu = firmware.memory.data(), frame->length = uint32_t(firmware.memory.size());
    }
    return 0;
  }
  if (frame->hasFrame() || firmware.ready.empty() || firmware.submitted.empty()) return 1;
  frame->noOutput = true;
  frame->token = firmware.ready.front();
  firmware.ready.erase(firmware.ready.begin());
  return 0;
}
int baldur_video_native_frame_release(uint32_t, sm8750video::native::Frame *frame) { *frame = {}; return 0; }
int baldur_video_native_frame_release_ext(uint32_t, sm8750video::native::Frame *frame, uint32_t, int slot, bool requeue)
{
  if (firmware.books) {
    std::lock_guard<std::mutex> l(firmware.lock);
    if (frame->memory) frame->memory->release();
    if (frame->index != ~0u) {
      assert(firmware.raws[frame->index].loaned);
      firmware.raws[frame->index].loaned = false;
      if (frame->zeroCopySlot >= 0 && (!requeue || slot != frame->zeroCopySlot)) assert(firmware.slots.erase(frame->zeroCopySlot) == 1);
      if (requeue) firmware.take(frame->index, slot);
    } else assert(!requeue || slot < 0);
  }
  *frame = {};
  return 0;
}
bool baldur_video_native_layout(uint32_t, sm8750video::native::Layout *out) { *out = {}; return true; }
bool baldur_video_native_zerocopy_init(uint32_t) { return true; }
int baldur_video_native_zerocopy_bind(uint32_t, IOMemoryDescriptor *, uint64_t, uint32_t, uint32_t *iova, int *slot)
{
  if (!firmware.books) return 1;
  std::lock_guard<std::mutex> l(firmware.lock);
  if (firmware.nextSlot % 7 == 6) { ++firmware.nextSlot; return 1; }   // now and then no place: that surface is copied to
  *slot = firmware.nextSlot++;
  *iova = 0x40000000;
  firmware.slots.insert(*slot);
  return 0;
}
void baldur_video_native_zerocopy_release_inflight(uint32_t, int) {}
int baldur_video_native_raw_free_index(uint32_t)
{
  if (!firmware.books) return 0;
  std::lock_guard<std::mutex> l(firmware.lock);
  for (unsigned i = 0; i < firmware.raws.size(); ++i) if (!firmware.raws[i].held && !firmware.raws[i].loaned) return int(i);
  return -1;
}
int baldur_video_native_raw_requeue(uint32_t, uint32_t index, uint32_t, int slot)
{
  if (!firmware.books) return 0;
  std::lock_guard<std::mutex> l(firmware.lock);
  firmware.take(index, slot);
  return 0;
}
void baldur_video_native_cancel(uint32_t) {}
int baldur_video_native_drain(uint32_t) { return 0; }
int baldur_video_native_drain_status(uint32_t, uint64_t *) { return 1; }
int baldur_video_native_close(uint32_t)
{
  std::lock_guard<std::mutex> l(firmware.lock);
  firmware.session = 0;
  return 0;
}
uint32_t baldur_video_native_event_seq(void)
{
  std::lock_guard<std::mutex> l(firmware.lock);
  return firmware.sequence;
}
void baldur_video_native_wake(void) { firmware.change([] {}); }
int baldur_video_native_wait(uint32_t seen, uint64_t deadlineUs)
{
  std::unique_lock<std::mutex> l(firmware.lock);
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(deadlineUs == UINT64_MAX ? 60 : 1);
  return firmware.event.wait_until(l, until, [&] { return firmware.sequence != seen; }) ? 1 : 2;
}
uint64_t baldur_video_native_deadline_us(uint32_t) { return UINT64_MAX; }
uint64_t baldur_video_native_irq_count(void) { return 0; }
}

// The driver reads the cache line's size to clean what it copied. macOS traps that instruction outside the kernel: answered here, 64 bytes.
void cacheType(int, siginfo_t *, void *context)
{
  auto &state = static_cast<ucontext_t *>(context)->uc_mcontext->__ss;
  const uint32_t instruction = *reinterpret_cast<const uint32_t *>(state.__pc);
  if ((instruction & ~31u) != 0xd53b0020u) { std::signal(SIGILL, SIG_DFL); return; }
  if ((instruction & 31) < 29) state.__x[instruction & 31] = 0x8444c004;
  state.__pc += 4;
}

int main()
{
  struct sigaction action = {};
  action.sa_sigaction = cacheType;
  action.sa_flags = SA_SIGINFO;
  sigaction(SIGILL, &action, nullptr);
  before();
  baldurvideo::gFix = true;
  framesInFirmware();
  completionInFlight();
  heldAdmission(false);
  heldAdmission(true);
  nothingInFlight();
  answerTwice();
  silentGuest();
  fullQueue();
  fullQueueHeldAdmission();
  droppedWhileWaiting();
  jumps();
  damagedPictures(false);
  damagedPictures(true);
  std::puts("VT decoder host session PASS: every frame completes before dinv is answered");
}

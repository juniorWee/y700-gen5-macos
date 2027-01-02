// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test of BtBringup.h, QcaCodec.h and HciH4.h on BoardSim.h: the four routes from a cold chip to HCI, in-band sleep all along, the
// fall-back from one route to the next, every fault with the hardware safe after it, and the port as macOS uses it afterwards.
//   c++ -std=c++20 -g -fsanitize=address,undefined -Wall -Wextra -Werror -I.. bringup_host.cpp -o bringup_host
//   ./bringup_host [folder with the tablet's own firmware files]
#include "BoardSim.h"
#include "../BtHciShim.h"
#include "../BtRadio.h"
#include "../BtAddress.h"
#include <memory>
#include <random>

using namespace baldurbt;
using namespace sim;

static int failures;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

static const uint8_t kAddress[6] = {0x02, 0x00, 0x00, 0x5e, 0x10, 0x01};   // made up, locally administered, display order
static uint8_t gNvm[kNvmMaxBytes];
static Bringup gB;
static const char *gFolder;

static std::unique_ptr<Board> board()
{
  auto b = std::make_unique<Board>();
  if (gFolder) CHECK(loadFiles(b->chip, gFolder));
  return b;
}
static Options options(Route route)
{
  Options o;
  o.setup.route = route;
  o.setup.address = kAddress;
  return o;
}
static Bytes patched(Bytes f, uint8_t baud)
{
  CHECK(patchNvm(f.data(), f.size(), baud).ok);
  return f;
}

static void checkUp(Board &b, Route route)
{
  const SetupResult &r = gB.setup;
  const uint32_t speed = route == Route::peripheral ? 8000000 : route == Route::slow ? 115200 : 3200000;
  CHECK(gB.up && gB.error == 0 && gB.step == kStepLocalVersion && r.error == 0 && r.baud == speed);
  CHECK(b.hostBaud() > speed - speed / 50 && b.hostBaud() < speed + speed / 50 && b.chip.baud == speed);
  CHECK(b.chip.rampatch == b.chip.files[route == Route::tlv || route == Route::slow ? "brhbtfw20.tlv" : "brhbtfw20.mbn"]);
  CHECK(!std::strcmp(r.nvm, "brhbtnv20.b34") && r.boardIdRead && r.boardId == 0x34 && !r.nvmFallback);
  CHECK(b.chip.nvm == patched(b.chip.files["brhbtnv20.b34"], uint8_t(baudCode(speed))));
  CHECK(r.nvmInfo.hciAfter == 0x03 || gFolder);
  CHECK(!(r.nvmInfo.hciAfter & 0x80) && !(r.nvmInfo.sleepAfter[0] & 1) && !(r.nvmInfo.sleepAfter[1] & 1));
  CHECK(!std::strcmp(r.build, "BTFW1") && r.local.manufacturer == 0x1d && r.addressIsNvmDefault && r.addressSet && r.addressKept);
  for (unsigned i = 0; i < 6; ++i) CHECK(b.chip.address[i] == kAddress[5 - i]);
  if (route == Route::peripheral) {
    CHECK(b.chip.periPatch == b.chip.files["brhperifw20.mbn"] && b.chip.tme == b.chip.files["tmel_peach_20.elf"]);
    CHECK(b.chip.periNvm == patched(b.chip.files["brhperinv20.bin"], uint8_t(baudCode(8000000))));
    CHECK(r.periNotes == 0x0e);
  }
  // Every byte reached the chip at its speed: only the core's own speed command, sent at the old one, is garbage to it.
  CHECK(b.chip.garbage == (speed == 3200000 ? 5u : 0u) && b.chip.junk == 0 && b.chip.beforeBoot == 0);
  CHECK(b.unclocked == 0 && b.overruns == 0 && b.badPinWrites == 0 && b.votesCleared == 0 && b.votesWithdrawn == 0);
  CHECK(gB.port.txTimeouts == 0 && gB.port.droppedPackets <= (route == Route::peripheral ? 8u : 1u));
  for (unsigned i = kPinCts; i <= kPinRx; ++i) CHECK(b.pinFunction(kPins[i].gpio) == 1);
}

static void testRoutes()
{
  for (unsigned i = 0; i < kRouteCount; ++i)
    for (unsigned variant = 0; variant < 4; ++variant) {
      const Route route = Route(i);
      auto b = board();
      b->chip.ibs = variant & 1;
      b->chip.needsPeripheral = route == Route::peripheral;
      if (variant & 2) {   // DFS on: level 0 7.3728, 3 51.2, 5 128 MHz
        b->dfsOn = true;
        const auto level = [&](unsigned l, const RcgEntry &e) {
          const RcgPlan p = planRcg(e.hz, 0, 0, 0, 0);
          b->gcc[kGccRcg + kRcgDfsPerf + 4 * l] = p.cfg;
          b->gcc[kGccRcg + kRcgDfsM + 4 * l] = p.m;
          b->gcc[kGccRcg + kRcgDfsN + 4 * l] = p.n;
        };
        level(0, kRcgTable[0]);
        level(3, kRcgTable[6]);
        level(5, kRcgTable[18]);
      }
      const Hw hw = hwFor(*b);
      const FwIo fw = fwFor(*b);
      const uint64_t t0 = b->us();
      const int rc = bringUp(gB, hw, options(route), fw, gNvm, sizeof gNvm);
      std::printf("%-34s ibs %u dfs %u: %s, step %d, %s; %.2f s, %u wakes of %u answered, %u acks, rx fifo peak %zu\n", routeName(route), variant & 1,
                  variant >> 1, bringupErrorName(rc), gB.step, setupErrorName(gB.setup.error), double(b->us() - t0) / 1e6, b->chip.wakesAnswered,
                  b->chip.wakesSent, gB.port.ibsAcks, b->rxPeak);
      CHECK(rc == kBtOk);
      checkUp(*b, route);
      CHECK(b->chip.wakesAnswered == b->chip.wakesSent && (b->chip.wakesSent != 0) == b->chip.ibs);
      CHECK(b->chip.unaskedAcks == 0);
      CHECK(b->steps.size() > 15 && b->steps[0] == kStepPark && b->steps[1] == kStepPower);
      safeOff(gB, hw);
      CHECK(b->safe() && (b->g(kGccVote) & kVoteBits) == kVoteBits);
      // And once more from there: a client that opens the device later.
      CHECK(bringUp(gB, hw, options(route), fw, gNvm, sizeof gNvm) == kBtOk && b->unclocked == 0 && b->chip.junk == 0);
      safeOff(gB, hw);
    }
}

struct Report {
  std::vector<int> rcs;
  std::vector<Route> routes;
};
static int climbWith(Board &b, Climb &c, Report &r)
{
  c.ctx = &r;
  c.report = [](void *ctx, const Bringup &, Route route, unsigned, int rc) {
    static_cast<Report *>(ctx)->rcs.push_back(rc);
    static_cast<Report *>(ctx)->routes.push_back(route);
  };
  static Hw hw;
  static FwIo fw;
  hw = hwFor(b);
  fw = fwFor(b);
  Options o = options(Route::mainline);
  return climb(gB, hw, o, fw, gNvm, sizeof gNvm, c);
}

static void testFallback()
{
  struct Case {
    const char *what;
    void (*setup)(Chip &);
    unsigned attempts;   // until it works; 0: never
    Route works;
  };
  static const Case cases[] = {
    {"the ELF patch refused", [](Chip &c) { c.refusesElf = true; }, 2, Route::tlv},
    {"no ELF on the partition: the TLV in its place", [](Chip &c) { c.files.erase("brhbtfw20.mbn"); }, 1, Route::mainline},
    {"deaf at 3.2 Mbit/s by the speed frame", [](Chip &c) { c.deafAt3M = true; }, 3, Route::peripheral},
    {"no other speed at all", [](Chip &c) { c.deafAt3M = c.deafAtPeripheral = true; }, 4, Route::slow},
    {"the core off until activated", [](Chip &c) { c.needsPeripheral = true; }, 3, Route::peripheral},
    {"the first three commands ignored", [](Chip &c) { c.deafCommands = 2; }, 1, Route::mainline},
    {"no answer to the patch configuration", [](Chip &c) { c.noPatchConfig = true; }, 1, Route::mainline},
    {"both patches refused", [](Chip &c) { c.refusesElf = c.refusesTlv = true; }, 0, Route::mainline},
    {"nothing answers", [](Chip &c) { c.deafCommands = ~0u; c.deafAtPeripheral = true; }, 0, Route::mainline},
  };
  for (const Case &c : cases)
    for (bool ibs : {false, true}) {
      auto b = board();
      b->chip.ibs = ibs;
      c.setup(b->chip);
      Climb climbing;
      Report r;
      const uint64_t t0 = b->us();
      const int rc = climbWith(*b, climbing, r);
      std::printf("%-48s ibs %u: %zu attempts, %s, %.1f s\n", c.what, ibs, r.rcs.size(), bringupErrorName(rc), double(b->us() - t0) / 1e6);
      CHECK((rc == 0) == (c.attempts != 0) && r.rcs.size() == (c.attempts ? c.attempts : 4u));
      CHECK(b->unclocked == 0 && b->badPinWrites == 0);
      if (c.attempts) {
        CHECK(r.routes.back() == c.works && climbing.first == c.works && gB.up && b->powerOns == c.attempts);
        safeOff(gB, hwFor(*b));
      }
      CHECK(b->safe() && !gB.up);
    }
  // A chip that takes signed patches only, as the tablet's: Linux's way and Android's start it.
  for (unsigned i = 0; i < kRouteCount; ++i) {
    auto b = board();
    b->chip.refusesTlv = true;
    const Route route = Route(i);
    const int rc = bringUp(gB, hwFor(*b), options(route), fwFor(*b), gNvm, sizeof gNvm);
    std::printf("signed patches only, %-34s: %s\n", routeName(route), bringupErrorName(rc));
    CHECK((rc == kBtOk) == (route == Route::mainline || route == Route::peripheral));
    safeOff(gB, hwFor(*b));
    CHECK(b->safe());
  }
  // One route only; and the route that worked first the next time.
  auto b = board();
  b->chip.refusesElf = true;
  Climb only;
  only.only = 0;
  Report r;
  CHECK(climbWith(*b, only, r) == kBtSetup && r.rcs.size() == 1 && b->safe());
  Climb next;
  next.first = Route::slow;
  Report q;
  auto healthy = board();
  CHECK(climbWith(*healthy, next, q) == 0 && q.routes.size() == 1 && q.routes[0] == Route::slow);
  safeOff(gB, hwFor(*healthy));
}

static void testFaults()
{
  struct Case {
    const char *what;
    void (*setup)(Board &);
    int error, step;
    size_t attempts;
  };
  static const Case cases[] = {
    {"the power sequencer fails", [](Board &b) { b.powerRc = -5; }, kBtPower, -kStepPower, 1},
    {"the votes do not stay", [](Board &b) { b.votesLost = true; }, kBtVote, -kStepClocks, 1},
    {"a branch never runs", [](Board &b) { b.stuckBranch = true; }, kBtBranch, -kStepClocks, 1},
    {"no UART firmware in the engine", [](Board &b) { b.fwRevision = 0x0166; }, kBtProtocol, -kStepSeCheck, 1},
    {"FIFO interface off", [](Board &b) { b.se[kIfDisable] = kFifoIfDisable; }, kBtFifo, -kStepSeCheck, 1},
    {"FIFO of no depth", [](Board &b) { b.hwParam1 = 0x20000000; }, kBtFifo, -kStepSeCheck, 1},
    {"the clock source never updates", [](Board &b) { b.rcgStuck = true; }, kBtRcg, -kStepSource, 1},
    {"no NVM at all", [](Board &b) { b.chip.files.erase("brhbtnv20.bin"); b.chip.files.erase("brhbtnv20.b34"); }, kBtSetup, -kStepNvm, 4},
    {"a damaged NVM", [](Board &b) { b.chip.files["brhbtnv20.b34"][7] = 0xff; }, kBtSetup, -kStepNvm, 4},
    {"no patch at all", [](Board &b) { b.chip.files.erase("brhbtfw20.mbn"); b.chip.files.erase("brhbtfw20.tlv"); }, kBtSetup, -kStepRampatch, 4},
    {"HCI_Reset refused", [](Board &b) { b.chip.resetFails = true; }, kBtSetup, -kStepReset, 4},
  };
  for (const Case &c : cases) {
    auto b = board();
    c.setup(*b);
    Climb climbing;
    Report r;
    const int rc = climbWith(*b, climbing, r);
    if (rc != c.error || gB.step != c.step || r.rcs.size() != c.attempts)
      std::printf("case '%s': %d (%s) at %d, %zu attempts\n", c.what, rc, bringupErrorName(rc), gB.step, r.rcs.size());
    CHECK(rc == c.error && gB.step == c.step && r.rcs.size() == c.attempts);
    CHECK(b->unclocked == 0 && b->badPinWrites == 0 && b->votesCleared == 0 && b->safe());
  }
  {   // the chip's RTS never asserts, but it listens: sent all the same, without waiting for CTS
    auto b = board();
    b->chip.ctsDead = true;
    Climb climbing;
    Report r;
    CHECK(climbWith(*b, climbing, r) == 0 && r.rcs.size() == 1 && gB.port.ignoreCts);
    safeOff(gB, hwFor(*b));
  }
  {   // stopped on request in the middle of the download
    auto b = board();
    b->cancelAtReceived = 60000;
    Climb climbing;
    Report r;
    CHECK(climbWith(*b, climbing, r) == kBtCancelled && r.rcs.size() == 1 && b->safe() && b->chip.rampatch.size() < 70000);
  }
  {   // the chip holds the line for 60 ms again and again
    auto b = board();
    b->chip.ctsHoldEvery = 20000;
    b->chip.ctsHoldUs = 60000;
    b->chip.ibs = true;
    CHECK(bringUp(gB, hwFor(*b), options(Route::mainline), fwFor(*b), gNvm, sizeof gNvm) == kBtOk);
    checkUp(*b, Route::mainline);
    safeOff(gB, hwFor(*b));
  }
  {   // the clocks already voted, bits of others in the word: nothing of theirs changes
    auto b = board();
    b->gcc[kGccVote] = 0x0be00000u | kVoteBits;
    CHECK(bringUp(gB, hwFor(*b), options(Route::tlv), fwFor(*b), gNvm, sizeof gNvm) == kBtOk && b->g(kGccVote) == (0x0be00000u | kVoteBits));
    safeOff(gB, hwFor(*b));
    CHECK(b->g(kGccVote) == (0x0be00000u | kVoteBits));
  }
  {   // an earlier owner left both sequencers running and words in the TX FIFO: none of them reaches the chip
    auto b = board();
    b->gcc[kGccVote] = kVoteBits;
    b->mActive = b->sActive = true;
    b->txRemaining = 100;
    b->txFifo = {0x01020304, 0xfdfdfdfd, 0x31313131};
    CHECK(bringUp(gB, hwFor(*b), options(Route::mainline), fwFor(*b), gNvm, sizeof gNvm) == kBtOk && gB.port.flushedWords == 3);
    checkUp(*b, Route::mainline);
    safeOff(gB, hwFor(*b));
    gB.port.flushedWords = 0;
  }
  {   // board ids without a file, unknown, forced; an address that the reset drops
    auto b = board();
    b->chip.boardId = 0x0099;
    CHECK(bringUp(gB, hwFor(*b), options(Route::mainline), fwFor(*b), gNvm, sizeof gNvm) == kBtOk);
    CHECK(gB.setup.nvmFallback && !std::strcmp(gB.setup.nvm, "brhbtnv20.bin"));
    b->chip.noBoardId = true;
    b->chip.forgetsAddress = true;
    CHECK(bringUp(gB, hwFor(*b), options(Route::mainline), fwFor(*b), gNvm, sizeof gNvm) == kBtOk);
    CHECK(!gB.setup.boardIdRead && !std::strcmp(gB.setup.nvm, "brhbtnv20.bin") && gB.setup.addressRewritten && !gB.setup.addressKept);
    for (unsigned i = 0; i < 6; ++i) CHECK(b->chip.address[i] == kAddress[5 - i]);
    Options o = options(Route::mainline);
    o.setup.nvmId = 0x34;
    CHECK(bringUp(gB, hwFor(*b), o, fwFor(*b), gNvm, sizeof gNvm) == kBtOk && !std::strcmp(gB.setup.nvm, "brhbtnv20.b34"));
    safeOff(gB, hwFor(*b));
  }
  {   // the peripheral side already patched, or without TME-L
    auto b = board();
    b->chip.alreadyPatched = true;
    CHECK(bringUp(gB, hwFor(*b), options(Route::peripheral), fwFor(*b), gNvm, sizeof gNvm) == kBtOk && b->chip.periPatch.empty() && b->chip.tme.empty());
    b->chip.alreadyPatched = b->chip.wantsTme = false;
    CHECK(bringUp(gB, hwFor(*b), options(Route::peripheral), fwFor(*b), gNvm, sizeof gNvm) == kBtOk && !b->chip.periPatch.empty() && b->chip.tme.empty());
    safeOff(gB, hwFor(*b));
  }
}

// After the set-up: whole packets for macOS, peripheral-side packets and in-band bytes taken out and answered, back-pressure, a sleeping chip.
static void testRaw()
{
  auto b = board();
  const Hw hw = hwFor(*b);
  b->chip.ibs = true;
  CHECK(bringUp(gB, hw, options(Route::mainline), fwFor(*b), gNvm, sizeof gNvm) == kBtOk);
  Port &p = gB.port;
  static uint8_t stream[4096];
  p.boundary.reset();
  p.rawHave = 0;
  p.raw = stream;
  p.rawCap = sizeof stream;
  // Now the chip uses in-band sleep all the same (as if the NVM's bits did nothing).
  b->chip.nvmDecidesIbs = false;
  b->chip.sentToHost.clear();
  std::mt19937 random(7);
  Bytes expected, got;
  unsigned peripheral = 0;
  for (unsigned round = 0; round < 400; ++round) {
    const unsigned kind = random() % 8;
    Bytes packet;
    if (kind == 0) {
      packet = {kH4PeriEvent, 0x00, 0xff, uint8_t(random() % 200)};
      for (unsigned i = 0; i < packet[3]; ++i) packet.push_back(uint8_t(random() % 4 ? 0xfd : 0x04));
      ++peripheral;
    } else if (kind < 4) {
      const unsigned n = random() % 600;
      packet = {kH4Acl, 0x01, 0x20, uint8_t(n), uint8_t(n >> 8)};
      while (packet.size() < 5 + n) packet.push_back(uint8_t(random()));
    } else {
      packet = {kH4Event, 0x3e, uint8_t(random() % 256)};
      for (unsigned i = 0; i < packet[2]; ++i) packet.push_back(uint8_t(random() % 3 ? 0xfd : random()));
    }
    if (kind) expected.insert(expected.end(), packet.begin(), packet.end());
    b->chip.packets.push_back({b->chip.baud, packet});
    const unsigned spins = random() % 4000;
    for (unsigned i = 0; i < spins || (round == 399 && got.size() < expected.size() && i < 400000); ++i) {
      (void)portPoll(p);
      CHECK(portServiceIbs(p) == 0);
      if (random() % 50 == 0 && p.rawHave) {   // the client takes some of it
        const size_t n = 1 + random() % p.rawHave;
        got.insert(got.end(), stream, stream + n);
        std::memmove(stream, stream + n, p.rawHave - n);
        p.rawHave -= n;
      }
      hw.udelay(hw.ctx, 5);
      if (round % 40 == 39 && i == 0) hw.msleep(hw.ctx, 45);   // long enough for the chip to fall asleep
    }
  }
  got.insert(got.end(), stream, stream + p.rawHave);
  CHECK(got == expected);
  CHECK(p.boundary.stats().peripheral == peripheral && p.boundary.stats().resyncs == 0 && p.boundary.stats().oversized == 0 && b->overruns == 0);
  CHECK(b->chip.wakesSent > 5 && b->chip.wakesAnswered == b->chip.wakesSent);
  std::printf("raw: %zu bytes of %zu, %u peripheral packets dropped, %u wakes answered, back-pressure %llu\n", got.size(), expected.size(), peripheral,
              b->chip.wakesAnswered, (unsigned long long)p.backpressurePolls);
  // A sleeping chip is woken before a packet, once; then the answer comes.
  p.rawHave = 0;
  hw.msleep(hw.ctx, 60);
  (void)portPoll(p);
  CHECK(p.chipSleeping);
  const unsigned wakes = b->chip.hostWakes;
  uint8_t cmd[4];
  CHECK(portSend(p, cmd, cmdPlain(cmd, sizeof cmd, kOpReadLocalVersion), 1000) == 0 && b->chip.hostWakes == wakes + 1 && !p.chipSleeping);
  for (unsigned i = 0; i < 2000 && p.rawHave < 15; ++i) {
    (void)portPoll(p);
    (void)portServiceIbs(p);
    hw.udelay(hw.ctx, 20);
  }
  CHECK(p.rawHave == 15 && stream[0] == kH4Event && stream[1] == kEvCommandComplete && b->chip.junk == 0);
  // The chip stops listening (CTS): the packet times out, its words are cleared away, the next one arrives whole.
  p.rawHave = 0;
  b->chip.holdUntil = b->us() + 400000;
  CHECK(portSend(p, cmd, 4, 100) == kBtTx && p.txTimeouts == 1);
  hw.msleep(hw.ctx, 500);
  CHECK(portSend(p, cmd, 4, 1000) == 0 && b->chip.junk == 0);
  CHECK(b->chip.log.back() == "cmd 1001");
  // No room: nothing is popped.
  p.rawCap = 8;
  p.rawHave = 4;
  const size_t waiting = b->rxFifo.size();
  hw.msleep(hw.ctx, 2);
  CHECK(portPoll(p) == 0 && b->rxFifo.size() >= waiting);
  p.raw = nullptr;
  safeOff(gB, hw);
  CHECK(b->safe());
}

// Sleeps without the engine, in the middle of everything the controller has to say: whatever the chip's main supply leaves of the engine,
// every byte arrives, and nothing touches the engine while it has no clocks.
static void testRest()
{
  for (const uint32_t speed : {3200000u, 115200u})
    for (unsigned supply = 0; supply < 2; ++supply) {   // 0: it stayed, only the clocks went; 1: the engine has forgotten everything
      auto b = board();
      const Hw hw = hwFor(*b);
      b->gcc[kGccVote] = 0x0be00000u;                   // the others' votes in the same word
      CHECK(bringUp(gB, hw, options(speed == 3200000 ? Route::mainline : Route::slow), fwFor(*b), gNvm, sizeof gNvm) == kBtOk && gB.port.baud == speed);
      Port &p = gB.port;
      static uint8_t stream[4096];
      p.boundary.reset();
      p.rawHave = 0;
      p.raw = stream;
      p.rawCap = sizeof stream;
      b->tail = 9;
      b->chip.sentToHost.clear();
      std::mt19937 random(11 + supply);
      Bytes expected, got;
      unsigned rests = 0, held = 0, commands = 0;
      const auto take = [&] {
        (void)portPoll(p);
        got.insert(got.end(), stream, stream + p.rawHave);
        p.rawHave = 0;
      };
      const size_t logged = b->chip.log.size();
      const unsigned errors = b->lineErrors;            // the changes of speed in the bring-up
      for (unsigned round = 0; round < 150; ++round) {
        Bytes packet = {kH4Event, 0x3e, uint8_t(random() % 256)};
        for (unsigned i = 0; i < packet[2]; ++i) packet.push_back(uint8_t(random()));
        expected.insert(expected.end(), packet.begin(), packet.end());
        b->chip.packets.push_back({b->chip.baud, packet});
        for (unsigned i = random() % 200; i; --i) {
          take();
          hw.udelay(hw.ctx, 5);
        }
        if (const char *why = uartRest(gB, hw)) {
          std::printf("rest refused: %s\n", why);
          CHECK(false);
          break;
        }
        ++rests;
        CHECK(!p.boundary.stats().resyncs && b->g(kGccVote) == 0x0be00000u && !b->rfr() && b->pinFunction(26) == 0);
        packet = {kH4Event, 0x05, 4, 0, 1, 0, 0x13};    // something happens meanwhile
        expected.insert(expected.end(), packet.begin(), packet.end());
        b->chip.packets.push_back({b->chip.baud, packet});
        const size_t before = b->chip.line.size();
        hw.msleep(hw.ctx, 5);
        held += b->chip.line.size() >= before && !b->chip.line.empty();
        if (supply) b->forget(false);
        CHECK(!uartBack(gB, hw) && (gB.uart.forgotten != 0) == (supply != 0) && b->g(kGccVote) == (0x0be00000u | kVoteBits) && b->rfr());
        for (unsigned i = kPinCts; i <= kPinRx; ++i) CHECK(b->pinFunction(kPins[i].gpio) == 1);
        if (round % 3 == 0) {                           // and the other way round
          uint8_t cmd[4];
          CHECK(portSend(p, cmd, cmdPlain(cmd, sizeof cmd, kOpReadLocalVersion), 1000) == 0);
          ++commands;
        }
      }
      for (unsigned quiet = 0, n = 0; quiet < 50 && n < 200000; ++n) {   // at most 20 s
        take();
        hw.udelay(hw.ctx, 100);
        quiet = b->chip.packets.empty() && b->chip.line.empty() ? quiet + 1 : 0;
      }
      CHECK(b->chip.log.size() == logged + commands && got.size() == expected.size() + 15 * commands);
      CHECK(got == b->chip.sentToHost);
      CHECK(rests == 150 && held == rests && b->lostBytes == 0 && b->unclocked == 0 && b->overruns == 0 && b->lineErrors == errors && b->chip.junk == 0);
      CHECK(b->badPinWrites == 0 && p.boundary.stats().resyncs == 0 && gB.up);

      // It says no, and works on, when the controller does not take what is on its way to it,
      uint8_t cmd[4];
      const unsigned n = cmdPlain(cmd, sizeof cmd, kOpReadLocalVersion);
      const auto worksOn = [&] {
        CHECK(!gB.uart.resting && b->g(kGccVote) == (0x0be00000u | kVoteBits) && b->rfr() && b->pinFunction(25) == 1 && b->pinFunction(26) == 1);
        take();
        got.clear();
        CHECK(portSend(p, cmd, n, 1000) == 0);
        for (unsigned i = 0; i < 100; ++i) {
          take();
          hw.udelay(hw.ctx, 100);
        }
        CHECK(got.size() == 15 && b->unclocked == 0 && b->lostBytes == 0);
      };
      detail::seWr(p, kUartTxTransLen, n, "a packet");
      detail::seWr(p, kMCmd0, kUartStartTx << kOpcodeShift, "a packet");
      b->chip.holdUntil = b->us() + 300000;
      detail::seWr(p, kTxFifo, packWord(cmd, n), "a packet");
      CHECK(uartRest(gB, hw) != nullptr);
      hw.msleep(hw.ctx, 400);
      for (unsigned i = 0; i < 100; ++i) take(), hw.udelay(hw.ctx, 100);
      worksOn();
      // when nobody takes what it has sent,
      p.rawCap = 8;
      p.rawHave = 4;
      b->chip.packets.push_back({b->chip.baud, {kH4Event, 0x05, 4, 0, 1, 0, 0x13}});
      hw.msleep(hw.ctx, 3);
      CHECK(uartRest(gB, hw) != nullptr);
      p.rawCap = sizeof stream;
      worksOn();
      // and when it does not stop sending.
      b->tail = 1u << 30;
      for (unsigned i = 0; i < 400; ++i) b->chip.packets.push_back({b->chip.baud, Bytes(100, 0x04)});
      p.raw = nullptr;                                  // the decoder takes all of it
      CHECK(uartRest(gB, hw) != nullptr && !gB.uart.resting && b->unclocked == 0);
      b->chip.packets.clear();
      b->chip.line.clear();
      b->tail = 0;
      (void)portPoll(p);

      // What cannot come back is taken down safely: a clock that stays off, an engine that is no UART any more.
      if (supply) {
        CHECK(!uartRest(gB, hw));
        b->forget(true);
        CHECK(uartBack(gB, hw) != nullptr);
      } else {
        CHECK(!uartRest(gB, hw));
        b->stuckBranch = true;
        CHECK(uartBack(gB, hw) != nullptr);
      }
      safeOff(gB, hw);
      CHECK(b->safe() && b->unclocked == 0 && b->badPinWrites == 0);
      // A controller that is off leaves only the votes, and the next bring-up gives them again.
      b->stuckBranch = false;
      b->fwRevision = 0x0266;
      CHECK(!uartRest(gB, hw) && b->g(kGccVote) == 0x0be00000u && !uartBack(gB, hw) && b->unclocked == 0);
      CHECK(bringUp(gB, hw, options(Route::mainline), fwFor(*b), gNvm, sizeof gNvm) == kBtOk && b->unclocked == 0);
      safeOff(gB, hw);
      std::printf("rest: %u sleeps at %u, %s: %zu bytes, none lost\n", rests, speed, supply ? "the engine forgot everything" : "the engine kept its settings", b->chip.sentToHost.size());
    }
}

// Random bytes into every parser: no crash, no read outside (the sanitizers watch), and the filter's output always frames.
static void testFuzz()
{
  std::mt19937 random(11);
  Bytes nvm = makeNvm(200);
  for (unsigned i = 0; i < 20000; ++i) {
    Bytes f = nvm;
    for (unsigned k = 0; k < 1 + random() % 4; ++k) f[random() % f.size()] = uint8_t(random());
    f.resize(random() % 5 ? f.size() : random() % f.size() + 1);
    (void)patchNvm(f.data(), f.size(), 0x11);
    (void)planDownload(f.data(), f.size(), uint32_t(f.size()), random() & 1);
  }
  for (unsigned i = 0; i < 300; ++i) {
    H4Boundary filter;
    H4Decoder check;
    Bytes out;
    for (unsigned k = 0; k < 3000; ++k) filter.feed(uint8_t(random() % 3 ? random() % 8 : random()), [&](const uint8_t *p, size_t n) { out.insert(out.end(), p, p + n); }, [](uint8_t) {});
    check.feed(out.data(), out.size(), [](uint8_t, const uint8_t *, size_t) {});
    CHECK(check.stats().resyncs == 0 && check.stats().ibs == 0);
  }
}

// The sleeps in the settings file: with them as Linux leaves them on this tablet, whatever the file says; without, both off.
static void testSleepTags()
{
  for (const bool sleep : {false, true})
    for (const uint8_t hci : {0x15, 0x95})
      for (const uint8_t deep : {0x00, 0x01}) {
        Bytes f = makeNvm(200);
        size_t hciAt = 0, deepAt = 0;
        for (size_t at = 4; at + 12 <= f.size(); at += size_t(12) + le16(&f[at + 2])) {
          if (le16(&f[at]) == kTagHci) hciAt = at + 12;
          if (le16(&f[at]) == kTagDeepSleep) deepAt = at + 12;
        }
        f[hciAt] = hci, f[deepAt] = deep, f[deepAt + 1] = 0x01;
        const NvmInfo r = patchNvm(f.data(), f.size(), 0x11, sleep);
        CHECK(r.ok && f[hciAt] == (sleep ? 0x95 : 0x15) && f[deepAt] == (sleep ? 1 : 0) && f[deepAt + 1] == (sleep ? 1 : 0) && f[hciAt + 1] == 0x11);
        CHECK(r.sleepBefore[0] == deep && r.sleepAfter[0] == f[deepAt] && r.hciAfter == f[hciAt]);
      }
}

// What the controller does by itself, from the commands that left and their answers.
static void testJobs()
{
  BtRadio r;
  BtRadio::Command list[BtRadio::kCommands];
  const auto tell = [&](uint16_t opcode, const Bytes &p, int status) {
    Bytes f = {1, uint8_t(opcode), uint8_t(opcode >> 8), uint8_t(p.size())};
    f.insert(f.end(), p.begin(), p.end());
    CHECK(r.room == 1);
    r.sent(f.data(), f.size());
    CHECK(r.room == 0);
    const Bytes ok = {0x0e, 4, 1, uint8_t(opcode), uint8_t(opcode >> 8), uint8_t(status)}, no = {0x0f, 4, uint8_t(-status), 1, uint8_t(opcode), uint8_t(opcode >> 8)};
    const Bytes &e = status < 0 ? no : ok;
    r.heard(e.data(), e.size());
  };
  const auto take = [&](unsigned n) {
    for (unsigned i = 0; i < n; ++i) tell(list[i].opcode(), Bytes(list[i].bytes + 4, list[i].bytes + list[i].size), 0);
  };
  const auto is = [&](const BtRadio::Command &c, const Bytes &b) { return Bytes(c.bytes, c.bytes + c.size) == b; };
  CHECK(r.pause(list) == 0 && r.resume(list) == 0);
  // Every kind, and only what the controller took.
  tell(0x200c, {1, 1}, 0);
  tell(0x200c, {0, 0}, 0x0c);
  tell(0x200a, {1}, 0);
  tell(0x2042, {1, 2, 3, 4, 5, 6}, 0);
  tell(0x2042, {0, 0, 0, 0, 0, 0}, -0x0c);
  tell(0x2039, {1, 3, 0, 0, 0, 0, 7, 1, 2, 3, 15, 0, 0, 9}, 0);
  tell(0x2039, {0, 1, 0, 0, 0, 0}, 0);
  tell(0x2039, {1, 1, 0xef, 0, 0, 0}, 0);                     // a set above ours: left alone
  tell(0x0c1a, {3}, 0);
  CHECK(r.now.count() == 5 && r.now.sets == (1u << 7 | 1u << 15));
  CHECK(r.pause(list) == 5);
  CHECK(is(list[0], {1, 0x0c, 0x20, 2, 0, 0}) && is(list[1], {1, 0x42, 0x20, 6, 0, 0, 0, 0, 0, 0}) && is(list[2], {1, 0x0a, 0x20, 1, 0}));
  CHECK(is(list[3], {1, 0x39, 0x20, 10, 0, 2, 7, 0, 0, 0, 15, 0, 0, 0}) && is(list[4], {1, 0x1a, 0x0c, 1, 0}));
  take(5);
  CHECK(r.now.count() == 0 && r.before.count() == 5 && r.resume(list) == 5);
  CHECK(is(list[0], {1, 0x1a, 0x0c, 1, 3}) && is(list[1], {1, 0x39, 0x20, 10, 1, 2, 7, 1, 2, 3, 15, 0, 0, 9}) && is(list[2], {1, 0x0a, 0x20, 1, 1}));
  CHECK(is(list[3], {1, 0x42, 0x20, 6, 1, 2, 3, 4, 5, 6}) && is(list[4], {1, 0x0c, 0x20, 2, 1, 1}));
  take(5);
  CHECK(r.now.count() == 5 && r.before.count() == 0 && r.resume(list) == 0);
  // One that could not be stopped goes on, and is not started a second time.
  CHECK(r.pause(list) == 5);
  for (unsigned i = 0; i < 5; ++i) tell(list[i].opcode(), Bytes(list[i].bytes + 4, list[i].bytes + list[i].size), i == 3 ? 0x0c : 0);
  CHECK(r.now.sets == (1u << 7 | 1u << 15) && r.resume(list) == 4);
  for (unsigned i = 0; i < 4; ++i) CHECK(list[i].opcode() != 0x2039);
  take(4);
  // What ends by itself: a scan with a duration, a set that was called back, a set that is removed; and everything at a reset.
  const Bytes over = {0x3e, 1, 0x11}, answered = {0x3e, 6, 0x12, 0, 7, 0x40, 0, 1}, joined = {0x3e, 19, 0x01, 0, 0x40, 0, 1};
  r.heard(over.data(), over.size());
  r.heard(answered.data(), answered.size());
  r.heard(joined.data(), joined.size());
  CHECK(!r.now.listensMore && r.now.sets == 1u << 15 && !r.now.calls && r.now.listens);
  tell(0x203c, {15}, 0);
  CHECK(!r.now.sets);
  tell(0x0c03, {}, 0);
  CHECK(r.now.count() == 0);
  // All sixteen sets at once fit into one command, and into the shim.
  Bytes all = {1, 16};
  for (uint8_t h = 0; h < 16; ++h) append(all, {h, h, 0, 1});
  tell(0x2039, all, 0);
  CHECK(r.pause(list) == 1 && list[0].size == 70 && list[0].size <= BtHciShim::kOwnBytes && BtRadio::kCommands <= BtHciShim::kOwnMost);
  // Nonsense changes nothing.
  std::mt19937 random(3);
  for (unsigned i = 0; i < 200000; ++i) {
    uint8_t b[80];
    const size_t n = random() % sizeof b;
    for (uint8_t &x : b) x = uint8_t(random());
    if (random() & 1) b[0] = 1, b[1] = uint8_t(random() & 1 ? 0x39 : 0x42), b[2] = 0x20, b[3] = uint8_t(n - 4);
    r.sent(b, n);
    b[0] = random() & 1 ? 0x0e : 0x3e;
    r.heard(b, n);
    CHECK(r.pause(list) <= BtRadio::kCommands && r.resume(list) <= BtRadio::kCommands);
  }
}

static void testAddress()
{
  const uint8_t seed[8] = {1, 2, 3, 4, 5, 6, 7, 8}, zeros[8] = {};
  uint8_t first[6], second[6];
  CHECK(deriveAddress(seed, sizeof seed, first) && deriveAddress(seed, sizeof seed, second) && !std::memcmp(first, second, 6));
  CHECK(addressValid(first) && (first[0] & 3) == 2);
  CHECK(!deriveAddress(zeros, sizeof zeros, second) && !deriveAddress(nullptr, sizeof seed, second) && !addressValid(zeros));
}

int main(int argc, char **argv)
{
  gFolder = argc > 1 ? argv[1] : nullptr;
  testRoutes();
  testFallback();
  testFaults();
  testRaw();
  testRest();
  testFuzz();
  testSleepTags();
  testJobs();
  testAddress();
  std::printf("bringup_host: %d failure(s)%s\n", failures, gFolder ? ", with the tablet's own files" : "");
  return failures != 0;
}

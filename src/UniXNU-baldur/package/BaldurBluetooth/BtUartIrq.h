// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: onepluspad-2pro-macos v0.14.1, drivers/soc/bluetooth/ErhaiBtUartIrq.h (UPSTREAM). Changed: the names, the interrupt number
// (BtHw.h), the wait is bounded, and the RX watermark follows the packet: one byte between two packets, inside one as many as are sure to
// come (at most a quarter of the FIFO, well below the level where RFR holds the chip), so that a report costs a few interrupts, not one a byte.
// The UART worker's sleep: the engine's RX interrupt (GIC SPI 587, INTID 619, level) or a kick wakes it, and after 250 ms it looks by
// itself, so a lost interrupt costs time and nothing else. Register facts: Linux geni-se.h, qcom_geni_serial.c.
#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef KERNEL
#include <IOKit/IOLocks.h>
#include <IOKit/IOReturn.h>
#include <kern/clock.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include "BtHw.h"
#include "GeniUart.h"
extern "C" IOReturn armcpu_spi_attach(uint32_t, bool, void (*)(void *), void *, uint32_t *, uint64_t *);
#endif

namespace baldurbt {

// A race-free wait: a generation count that every kick raises, checked again after the wait is asserted.
struct BtWakeGate {
  volatile uint32_t gen = 0;

  uint32_t load() const { return __atomic_load_n(&gen, __ATOMIC_SEQ_CST); }

  template <class WakeFn>
  void kick(WakeFn wake)
  {
    __atomic_add_fetch(&gen, 1u, __ATOMIC_SEQ_CST);
    wake();
  }

  template <class ArmFn, class ReadyFn, class AssertFn, class UnlockFn, class BlockFn, class LockFn, class ClearFn, class DisarmFn>
  bool waitIfIdle(bool canSleep, uint32_t obs, bool rxPending, ArmFn arm, ReadyFn ready, AssertFn assertWait,
                  UnlockFn unlock, BlockFn block, LockFn lock, ClearFn clearWait, DisarmFn disarm)
  {
    if (!canSleep || rxPending || load() != obs) return false;
    if (!arm()) return false;
    bool slept = false;
    if (load() == obs && !ready() && assertWait()) {
      if (load() == obs && !ready()) {
        unlock();
        block();
        lock();
        slept = true;
      } else {
        clearWait();
      }
    }
    disarm();
    return slept;
  }
};

// While the worker sleeps only the two RX FIFO bits may raise the engine's interrupt; it is off at SE_IRQ_EN the rest of the time.
struct BtGeniIrqOps {
  static constexpr uint32_t kRegSIrqStatus = 0x640u, kRegSIrqEn = 0x644u, kRegSIrqClear = 0x648u,
                            kRegSIrqEnSet = 0x64cu, kRegSIrqEnClear = 0x650u,
                            kRegRxFifoStatus = 0x804u, kRegRxWatermark = 0x810u, kRegSeIrqEn = 0xe1cu;
  static constexpr uint32_t kBitRxIrqs = (1u << 26) | (1u << 27);
  static constexpr uint32_t kBitRxWords = (1u << 25) - 1u;
  static constexpr uint32_t kBitSeSIrqOut = 1u << 3;

  template <class Rd, class Wr>
  static void maskInIsr(Rd rd, Wr wr)
  {
    wr(kRegSeIrqEn, 0u);
    (void)rd(kRegSeIrqEn);
  }

  template <class Rd, class Wr>
  static void disarm(Rd rd, Wr wr, uint32_t &savedEn, bool &hasSaved)
  {
    maskInIsr(rd, wr);
    if (!hasSaved) return;
    const uint32_t cur = rd(kRegSIrqEn);
    if (const uint32_t d = cur & ~savedEn) wr(kRegSIrqEnClear, d);
    if (const uint32_t a = savedEn & ~cur) wr(kRegSIrqEnSet, a);
    hasSaved = false;
  }

  template <class Rd, class Wr>
  static bool arm(Rd rd, Wr wr, uint32_t &savedEn, bool &hasSaved)
  {
    if ((rd(kRegRxFifoStatus) & kBitRxWords) != 0u) return false;
    const uint32_t curEn = rd(kRegSIrqEn);
    if (!hasSaved) {
      savedEn = curEn;
      hasSaved = true;
    }
    if (const uint32_t d = curEn & ~kBitRxIrqs) wr(kRegSIrqEnClear, d);
    if (const uint32_t a = kBitRxIrqs & ~curEn) wr(kRegSIrqEnSet, a);
    if (const uint32_t st = rd(kRegSIrqStatus)) wr(kRegSIrqClear, st);
    if ((rd(kRegRxFifoStatus) & kBitRxWords) != 0u) {
      disarm(rd, wr, savedEn, hasSaved);
      return false;
    }
    wr(kRegSeIrqEn, kBitSeSIrqOut);
    (void)rd(kRegSeIrqEn);
    return true;
  }
};

#ifdef KERNEL
static_assert(BtGeniIrqOps::kRegSIrqStatus == kSIrqStatus &&
              BtGeniIrqOps::kRegSIrqEn == kSIrqEn &&
              BtGeniIrqOps::kRegSIrqClear == kSIrqClear &&
              BtGeniIrqOps::kRegRxFifoStatus == kRxFifoStatus &&
              BtGeniIrqOps::kRegRxWatermark == kRxWatermark &&
              BtGeniIrqOps::kRegSeIrqEn == kSeIrqEn &&
              BtGeniIrqOps::kBitRxIrqs == (kSRxFifoWatermark | kSRxFifoLast),
              "GENI IRQ register mismatch");

struct BtUartIrq {
  IOSimpleLock *lock = nullptr;
  IOLock *wakeLock = nullptr;
  void *wakeEvent = nullptr;
  uintptr_t seVa = 0;
  bool attached = false, hasSavedSIrqEn = false;
  uint32_t savedSIrqEn = 0, watermark = 0;   // the RX watermark as last written (0: not by this)
  uint64_t irqCount = 0;
  BtWakeGate wake;

  static uint32_t mmioRd(uintptr_t a)
  {
    uint32_t v;
    __asm__ volatile("ldr %w0, [%1]" : "=r"(v) : "r"(a) : "memory");
    return v;
  }
  static void mmioWr(uintptr_t a, uint32_t v)
  {
    __asm__ volatile("str %w0, [%1]\n dsb sy" : : "r"(v), "r"(a) : "memory");
  }

  bool init(IOLock *wl, void *we)
  {
    wakeLock = wl;
    wakeEvent = we;
    return (lock = IOSimpleLockAlloc()) != nullptr;
  }

  void kick()
  {
    wake.kick([&] {
      if (wakeEvent) thread_wakeup_prim(static_cast<event_t>(wakeEvent), FALSE, THREAD_AWAKENED);
    });
  }

  static void onIrq(void *ctx)
  {
    auto *s = static_cast<BtUartIrq *>(ctx);
    IOSimpleLockLock(s->lock);
    if (s->seVa) {
      BtGeniIrqOps::maskInIsr([&](uint32_t r) { return mmioRd(s->seVa + r); },
                              [&](uint32_t r, uint32_t v) { mmioWr(s->seVa + r, v); });
    }
    IOSimpleLockUnlock(s->lock);
    __atomic_add_fetch(&s->irqCount, 1u, __ATOMIC_RELAXED);
    s->kick();
  }

  void mask(bool clearVa)
  {
    if (!lock) return;
    const IOInterruptState s = IOSimpleLockLockDisableInterrupt(lock);
    if (seVa) {
      BtGeniIrqOps::disarm([&](uint32_t r) { return mmioRd(seVa + r); }, [&](uint32_t r, uint32_t v) { mmioWr(seVa + r, v); },
                           savedSIrqEn, hasSavedSIrqEn);
    }
    if (clearVa) {
      seVa = 0;
      hasSavedSIrqEn = false;
    }
    IOSimpleLockUnlockEnableInterrupt(lock, s);
  }

  IOReturn bindAndAttach(uintptr_t va, uint32_t &rb)
  {
    if (!lock) return kIOReturnNotReady;
    const IOInterruptState s = IOSimpleLockLockDisableInterrupt(lock);
    seVa = va;
    hasSavedSIrqEn = false;
    watermark = 0;
    IOSimpleLockUnlockEnableInterrupt(lock, s);
    if (attached) return kIOReturnSuccess;
    uint64_t router = 0;
    const IOReturn rc = armcpu_spi_attach(kSpiUart + 32u, false, onIrq, this, &rb, &router);
    attached = rc == kIOReturnSuccess;
    return rc;
  }

  // `bytes`: how many to wait for.
  bool sleepIfIdle(bool canSleep, uint32_t obs, bool rxPending, uint32_t bytes)
  {
    return wake.waitIfIdle(
        canSleep, obs, rxPending,
        [&]() -> bool {
          if (!lock || !attached) return false;
          const IOInterruptState s = IOSimpleLockLockDisableInterrupt(lock);
          if (seVa && watermark != bytes) {
            mmioWr(seVa + kRxWatermark, bytes);
            watermark = bytes;
          }
          const bool ok = seVa != 0 && BtGeniIrqOps::arm([&](uint32_t r) { return mmioRd(seVa + r); },
                                                         [&](uint32_t r, uint32_t v) { mmioWr(seVa + r, v); }, savedSIrqEn, hasSavedSIrqEn);
          IOSimpleLockUnlockEnableInterrupt(lock, s);
          return ok;
        },
        [&] { return seVa && (mmioRd(seVa + kRxFifoStatus) & kRxWordsMask) >= bytes; },
        [&] { return assert_wait_timeout(static_cast<event_t>(wakeEvent), THREAD_UNINT, 250, NSEC_PER_MSEC) == THREAD_WAITING; },
        [&] { IOLockUnlock(wakeLock); },
        [&] { thread_block(THREAD_CONTINUE_NULL); },
        [&] { IOLockLock(wakeLock); },
        [&] { clear_wait(current_thread(), THREAD_AWAKENED); },
        [&] { mask(false); });
  }
};
#endif

}  // namespace baldurbt

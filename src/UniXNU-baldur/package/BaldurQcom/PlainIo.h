// SPDX-License-Identifier: BSD-2-Clause-Patent
// One register, one plain load or store of its own size. The only way our drivers reach a register the hypervisor may stand in front of.
//
// Gunyah keeps some pages for itself, the address units' among them, and answers in the chip's place. The processor tells it which register it was and which
// word to fill only for a plain load or store. For one that moves its pointer on as well (ldr w0, [x1], #4), or takes two words at once (ldp), it tells
// nothing, and the hypervisor answers with an external abort. A bare volatile access in a loop becomes such a load whenever the compiler likes it better:
// on 30 December 2026 that stopped the tablet in every sleep that let the graphics block rest. Linux writes its accessors like this for the same reason.
// Every store comes from a register of its own, never from wzr: Qualcomm's address units need that too.
#pragma once
#include <stdint.h>

namespace baldur_io {

inline uint32_t load32(uintptr_t at) { uint32_t v; __asm__ volatile("ldr %w0, [%1]" : "=r"(v) : "r"(at) : "memory"); return v; }
inline uint16_t load16(uintptr_t at) { uint32_t v; __asm__ volatile("ldrh %w0, [%1]" : "=r"(v) : "r"(at) : "memory"); return uint16_t(v); }
inline uint8_t load8(uintptr_t at) { uint32_t v; __asm__ volatile("ldrb %w0, [%1]" : "=r"(v) : "r"(at) : "memory"); return uint8_t(v); }
// Without a barrier: for whoever sets many and waits once.
inline void put32(uintptr_t at, uint32_t v) { __asm__ volatile("str %w0, [%1]" : : "r"(v), "r"(at) : "memory"); }
// It has arrived before anything after it begins.
inline void store32(uintptr_t at, uint32_t v) { __asm__ volatile("str %w0, [%1]\n\tdsb sy" : : "r"(v), "r"(at) : "memory"); }
inline void store16(uintptr_t at, uint16_t v) { __asm__ volatile("strh %w0, [%1]\n\tdsb sy" : : "r"(uint32_t(v)), "r"(at) : "memory"); }
inline void store8(uintptr_t at, uint8_t v) { __asm__ volatile("strb %w0, [%1]\n\tdsb sy" : : "r"(uint32_t(v)), "r"(at) : "memory"); }

}

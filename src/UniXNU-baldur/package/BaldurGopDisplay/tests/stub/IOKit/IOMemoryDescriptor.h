// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <libkern/c++/OSObject.h>
#include <stdint.h>
enum {kIOReturnSuccess = 0, kIOMapAnywhere = 1, kIOMapReadOnly = 0x1000, kIOMapCopybackCache = 0x300};
class IOMemoryMap : public OSObject {
public:
    static inline std::atomic<int> live{0};
    uint64_t at, bytes;
    IOMemoryMap(uint64_t a, uint64_t n) : at(a), bytes(n) { ++live; }
    void gone() override { --live; delete this; }
    uint64_t getVirtualAddress() const { return at; }
    uint64_t getLength() const { return bytes; }
};
class IOMemoryDescriptor : public OSObject {
public:
    void *at = nullptr;
    uint64_t bytes = 0;
    std::atomic<int> wired{0};
    bool refuses = false;
    int prepare() { if (refuses) return 1; ++wired; return 0; }
    int complete() { --wired; return 0; }
    IOMemoryMap *map(uint32_t) { return new IOMemoryMap(reinterpret_cast<uint64_t>(at), bytes); }
};

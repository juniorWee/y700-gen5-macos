// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <atomic>
class OSObject {
public:
    std::atomic<int> held{1};
    virtual ~OSObject() {}
    virtual void gone() {}                                          // the last reference: only what is made in here goes away
    void retain() { ++held; }
    void release() { if (!--held) gone(); }
};
#define OSDynamicCast(type, object) dynamic_cast<type *>(object)

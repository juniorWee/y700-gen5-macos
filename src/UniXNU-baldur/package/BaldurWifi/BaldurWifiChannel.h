// SPDX-License-Identifier: BSD-2-Clause-Patent
// The request channel of IO80211.framework, for the user clients of en0 and awdl0 (selector 0). From UniXNU-sheng package/ShengEthernet.cpp.
#pragma once
#include "BaldurWifiInternal.h"
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOUserClient.h>
#include <string.h>
#include <sys/errno.h>

namespace baldur_wifi_channel {

constexpr unsigned long kSetRequest = 0x802869c8ul, kGetRequest = 0xc02869c9ul;   // SIOCSA80211, SIOCGA80211

// The request itself (its interface, type, value and length) and its data, both in kernel memory; the answer is written over them.
using Handler = int (*)(unsigned long command, void *request, void *data, uint32_t capacity);

// Selector 0 as IO80211.framework 26C5035r calls it: in {request code, data length, data[0x3c00], the 40-byte request}, out the answer's
// data (4 bytes holding the value for a request without data); the result is the request's errno.
enum : uint32_t {kInputSize = 0x3c30, kDataAt = 8, kDataMax = 0x3c00, kRequestAt = 0x3c08, kTypeAt = kRequestAt + 16,
                 kValueAt = kRequestAt + 20, kLengthAt = kRequestAt + 24};

static inline uint32_t word(const uint8_t *input, uint32_t at)
{
    uint32_t value;
    memcpy(&value, input + at, sizeof value);
    return value;
}
static inline IOReturn answerByte(IOExternalMethodArguments *args, uint8_t value)
{
    if (!args->structureOutput || args->structureOutputSize < 1) return kIOReturnBadArgument;
    *static_cast<uint8_t *>(args->structureOutput) = value;
    args->structureOutputSize = 1;
    return kIOReturnSuccess;
}
static inline bool readInput(IOExternalMethodArguments *args, uint8_t *input)
{
    if (IOMemoryDescriptor *in = args->structureInputDescriptor) {
        if (in->getLength() != kInputSize || in->prepare() != kIOReturnSuccess) return false;
        const bool all = in->readBytes(0, input, kInputSize) == kInputSize;
        in->complete();
        return all;
    }
    if (!args->structureInput || args->structureInputSize != kInputSize) return false;
    memcpy(input, args->structureInput, kInputSize);
    return true;
}
static inline IOReturn writeOutput(IOExternalMethodArguments *args, const void *from, uint32_t bytes)
{
    if (IOMemoryDescriptor *out = args->structureOutputDescriptor) {
        if (bytes > args->structureOutputDescriptorSize) bytes = args->structureOutputDescriptorSize;
        if (out->prepare() != kIOReturnSuccess) return kIOReturnVMError;
        const bool all = out->writeBytes(0, from, bytes) == bytes;
        out->complete();
        if (!all) return kIOReturnVMError;
        args->structureOutputDescriptorSize = bytes;
    } else if (args->structureOutput) {
        if (bytes > args->structureOutputSize) bytes = args->structureOutputSize;
        memcpy(args->structureOutput, from, bytes);
        args->structureOutputSize = bytes;
    }
    return kIOReturnSuccess;
}
static inline IOReturn carryOut(IOExternalMethodArguments *args, uint8_t *input, bool set, bool administrator, Handler handler)
{
    const uint32_t sent = word(input, 4);
    const uint32_t room = args->structureOutputDescriptor ? args->structureOutputDescriptorSize : args->structureOutputSize;
    // The framework leaves the request's own length empty: a set has as much data as it sent; a get sends the size of its buffer or,
    // for a single value, nothing and has room for four bytes.
    uint32_t length = word(input, kLengthAt);
    if (!length) length = set ? sent : sent ? (sent < room ? sent : room) : room == 4 ? 0 : room;
    if (length > kDataMax && !set) length = kDataMax;
    if (length > kDataMax || sent > kDataMax) return kIOReturnBadArgument;
    if (set && !administrator) {
        WLOG("a set request %u without the administrator privilege is refused", word(input, kTypeAt));
        return kIOReturnNotPrivileged;
    }
    memcpy(input + kLengthAt, &length, sizeof length);
    if (sent < length) memset(input + kDataAt + sent, 0, length - sent);
    const int error = handler ? handler(set ? kSetRequest : kGetRequest, input + kRequestAt, input + kDataAt, length) : ENXIO;
    if (error || set) return static_cast<IOReturn>(error);
    const uint32_t answered = word(input, kLengthAt);
    if (!answered) return writeOutput(args, input + kValueAt, 4);
    return writeOutput(args, input + kDataAt, answered < kDataMax ? answered : static_cast<uint32_t>(kDataMax));
}
static inline IOReturn request(IOExternalMethodArguments *args, bool administrator, Handler handler)
{
    uint8_t *input = static_cast<uint8_t *>(IOMallocZeroData(kInputSize));
    if (!input) return kIOReturnNoMemory;
    IOReturn result = kIOReturnBadArgument;
    const bool read = readInput(args, input);
    const uint32_t code = word(input, 0);
    if (read && (code == kSetRequest || code == kGetRequest)) {
        result = carryOut(args, input, code == kSetRequest, administrator, handler);
    } else {
        static unsigned told;
        if (told < 8) {
            ++told;
            WLOG("a request the framework sent is not understood: %s, code %x", read ? "read" : "wrong size", code);
        }
    }
    memset(input, 0, kInputSize);                               // it may hold a password
    __asm__ volatile("" : : "r"(input) : "memory");
    IOFreeData(input, kInputSize);
    return result;
}

}  // namespace baldur_wifi_channel

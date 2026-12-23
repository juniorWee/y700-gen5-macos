// SPDX-License-Identifier: BSD-2-Clause-Patent
// The one SMC key macOS 27's battery settings need: CHLS, the charge limit. Pure code for the host tests.
// From yzddmr6/onepluspad-2pro-macos f28ed30f854d, drivers/soc/power/SmcChargeLimit.h (Copyright (c) 2026 yzddMr6 and contributors), shortened.
//
// Checked here against powerd of macOS 27.2: it opens a service of class "AppleSMC" with client type 1, calls method 0 (open), method 2 with
// 0x50 bytes in and out and method 1 (close). To write a key it asks for its size first (command 9 at +0x2a, size at +0x1c, result at +0x28; 0x84:
// no such key), then sends command 6 with the value at +0x30. CHLS is two bytes: the limit in percent (0: none) and bits of its policy.
// libSMC (PerfPowerServices) uses client type 0, 0xa8 bytes and command 8, which lists the keys: 0xb8 ends the list.
#pragma once
#include <stdint.h>
#include <string.h>

namespace baldur_smc {

constexpr uint32_t kChls = 0x43484c53, kBytes = 0x50, kLongBytes = 0xa8;
constexpr uint8_t kRead = 5, kWrite = 6, kKeyAtIndex = 8, kInfo = 9, kFine = 0, kNoSuchKey = 0x84, kNoMoreKeys = 0xb8;

struct Data {
    uint32_t key;               // +0x00
    uint8_t version[24];        // +0x04
    uint32_t size, type;        // +0x1c, +0x20
    uint8_t attributes, pad[3]; // +0x24
    uint8_t result, status, command, pad2;   // +0x28, +0x29, +0x2a
    uint32_t index;             // +0x2c
    uint8_t bytes[32];          // +0x30
};
static_assert(sizeof(Data) == kBytes && __builtin_offsetof(Data, size) == 0x1c && __builtin_offsetof(Data, result) == 0x28 &&
              __builtin_offsetof(Data, command) == 0x2a && __builtin_offsetof(Data, bytes) == 0x30, "layout of powerd's messages");

enum class Answer : uint8_t {Done, Store, BadArgument, Unsupported};

constexpr bool limitValid(uint32_t percent) { return !percent || (percent >= 55 && percent <= 100); }

// One call of method 2. Store: the caller keeps in.bytes[0] and [1] as the new limit and policy.
inline Answer call(const void *in, uint32_t inBytes, void *out, uint32_t outBytes, uint8_t limit, uint8_t policy)
{
    if (!in || !out || inBytes != outBytes || (inBytes != kBytes && inBytes != kLongBytes)) return Answer::BadArgument;
    Data q, a = {};
    memcpy(&q, in, sizeof q);
    Answer answer = Answer::Done;
    a.command = q.command;
    if (q.command == kKeyAtIndex) {
        a.result = kNoMoreKeys;
    } else if (q.key != kChls) {
        a.key = q.key;
        a.size = q.size;
        a.result = kNoSuchKey;
    } else {
        a.key = q.key;
        a.size = 2;
        a.result = kFine;
        switch (q.command) {
        case kInfo: break;
        case kRead:
            a.bytes[0] = limit;
            a.bytes[1] = policy;
            break;
        case kWrite:
            if (q.size != 2 || !limitValid(q.bytes[0])) return Answer::BadArgument;
            answer = Answer::Store;
            break;
        default: return Answer::Unsupported;
        }
    }
    memset(out, 0, outBytes);
    memcpy(out, &a, sizeof a);
    return answer;
}

}  // namespace baldur_smc

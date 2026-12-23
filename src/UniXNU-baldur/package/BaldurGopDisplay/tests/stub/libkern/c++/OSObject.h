// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <atomic>
class OSObject {public: std::atomic<int> held{1}; void retain() { ++held; } void release() { --held; }};

// SPDX-License-Identifier: BSD-2-Clause-Patent
// baldur-video-fix=1: corrections that yzddmr6/onepluspad-2pro-macos made after 1668881, the state this driver was taken from (UPSTREAM lists them).
// 0 or absent: every place behaves as before. Set once, before the first session; the host tests run with both.
#pragma once
namespace baldurvideo {
#ifdef KERNEL
extern bool gFix;             // BaldurVideo.cpp
#else
inline bool gFix = false;
#endif
}

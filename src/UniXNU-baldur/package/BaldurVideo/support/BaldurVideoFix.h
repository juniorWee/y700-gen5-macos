// SPDX-License-Identifier: BSD-2-Clause-Patent
// baldur-video-fix=1: corrections that yzddmr6/onepluspad-2pro-macos made after 1668881, the state this driver was taken from (UPSTREAM lists them).
// 2: and the players' picture buffers are asked for as large as the decoder writes them (olivezane/UniXNU-caihong 96eca05).
// 3: and a jump in a film with open groups of pictures keeps its session, and corrupt data costs one picture (yzddmr6 32a9fa3).
// 0 or absent: every place behaves as before. Set once, before the first session; the host tests run with both.
#pragma once
namespace baldurvideo {
#ifdef KERNEL
extern bool gFix;             // BaldurVideo.cpp
extern bool gRoom;
extern bool gJump;
#else
inline bool gFix = false;
inline bool gRoom = false;
inline bool gJump = false;
#endif
}

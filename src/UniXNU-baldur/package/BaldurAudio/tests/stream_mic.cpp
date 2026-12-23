// SPDX-License-Identifier: BSD-2-Clause-Patent
// BaldurAudioMic.cpp as it is, and a look inside for stream_host.cpp.
#include "mock_kernel.h"
#include "../BaldurAudioMic.cpp"
#include "stream_sim.h"

extern "C" struct sim_mic sim_mic(void)
{
    struct sim_mic s = {};
    if (!m) return s;
    s.exists = 1; s.up = m->up; s.running = m->running; s.runs = m->runs; s.faults = m->faults; s.early = m->early; s.bad = m->bad; s.late = m->late;
    s.strays = m->strays; s.resyncs = m->resyncs; s.slipped = m->slipped; s.taken = m->taken; s.dead = m->dead; s.why = m->why;
    s.ready = m->page && (m->page->state & ShengAudioInputReady);
    return s;
}
extern "C" int sim_mic_ring_silent(void)
{
    if (!m || !m->frame) return 1;
    for (uint32_t i = 0; i < kRingFrames; ++i) if (m->frame[i]) return 0;
    return 1;
}

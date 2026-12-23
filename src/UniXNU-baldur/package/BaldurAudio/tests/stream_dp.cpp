// SPDX-License-Identifier: BSD-2-Clause-Patent
// BaldurAudioDp.cpp as it is, and a look inside for stream_host.cpp.
#include "mock_kernel.h"
#include "../BaldurAudioReach.h"
#include "stream_sim.h"
static uint32_t simPiece(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint64_t address, uint32_t handle, uint32_t bytes);
#define baldur_audio_ar_dp_write simPiece
#include "../BaldurAudioDp.cpp"
#undef baldur_audio_ar_dp_write

static uint32_t simPiece(uint8_t *out, uint32_t capacity, uint32_t port, uint32_t token, uint64_t address, uint32_t handle, uint32_t bytes)
{
    static uint32_t run, resyncs;
    sim_dp_piece(token, d->next, static_cast<uint32_t>(d->page->consumed - d->next), d->runs != run || d->resyncs != resyncs, static_cast<int>(d->runs), d->page->written);
    run = d->runs;
    resyncs = d->resyncs;
    return baldur_audio_ar_dp_write(out, capacity, port, token, address, handle, bytes);
}
extern "C" struct sim_dp sim_dp(void)
{
    struct sim_dp s = {};
    if (!d) return s;
    s.exists = 1; s.up = d->up; s.running = d->running; s.runs = d->runs; s.faults = d->faults; s.serving = d->serving; s.dead = d->dead; s.want = d->want;
    s.plugged = d->page->plugged; s.lost = d->lost; s.bad = d->bad; s.late = d->late; s.resyncs = d->resyncs; s.strays = d->strays; s.sent = d->sent; s.back = d->back;
    s.slipped = d->slipped; s.target = d->target; s.consumed = d->page->consumed; s.why = d->why;
    return s;
}
extern "C" int sim_dp_ring_silent(void)
{
    if (!d) return 1;
    for (uint32_t i = 0; i < kRingFrames; ++i) if (d->frame[i]) return 0;
    return 1;
}

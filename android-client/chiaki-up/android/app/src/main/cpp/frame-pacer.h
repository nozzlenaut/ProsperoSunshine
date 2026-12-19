// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#ifndef PROSPERO_FRAME_PACER_H
#define PROSPERO_FRAME_PACER_H

#include <stdint.h>

// MediaCodec already decodes complete frames. Retain no extra compressed
// frames: ask the Surface compositor to present slightly early frames on
// a regular cadence, with a strict latency budget and no catch-up backlog.
#define FRAME_PACER_MAX_US 8000u
#define FRAME_PACER_REANCHOR_US 4000u

typedef struct {
    uint64_t last_target_us;
    uint64_t last_ready_us;
} FramePacer;

typedef struct {
    uint64_t target_us;
    uint64_t interval_error_us;
    int long_gap;
    int resync;
} FramePacerResult;

static inline FramePacerResult frame_pacer_next(FramePacer *p, uint64_t now_us, uint32_t fps)
{
    FramePacerResult r = {0, 0, 0, 0};
    uint64_t period = 1000000u / (fps == 30 ? 30u : 60u);
    if(p->last_ready_us && now_us >= p->last_ready_us)
    {
        uint64_t interval = now_us - p->last_ready_us;
        r.interval_error_us = interval > period ? interval - period : period - interval;
        r.long_gap = interval > period + period / 2;
    }
    uint64_t next = p->last_target_us ? p->last_target_us + period : now_us + FRAME_PACER_REANCHOR_US;
    if(next < now_us)
    {
        // A late frame must never be forced to catch up to a stale clock.
        r.resync = 1;
        next = now_us + FRAME_PACER_REANCHOR_US;
    }
    if(next > now_us + FRAME_PACER_MAX_US)
    {
        // A burst may exceed the pacing budget. Re-anchor instead of
        // accumulating latency or discarding a decoded frame.
        r.resync = 1;
        next = now_us + FRAME_PACER_MAX_US;
    }
    r.target_us = next;
    p->last_ready_us = now_us;
    p->last_target_us = next;
    return r;
}

#endif

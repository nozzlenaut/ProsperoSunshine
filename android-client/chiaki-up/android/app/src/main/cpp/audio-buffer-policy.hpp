// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#ifndef PROSPERO_AUDIO_BUFFER_POLICY_HPP
#define PROSPERO_AUDIO_BUFFER_POLICY_HPP
#include <cstdint>
#include <algorithm>

// Audio callback owns this state. Increase the recovery reservoir after
// starvation; slowly unwind it after stable playback. Stay below the old
// maximum backlog; trim a little at a time rather than cutting 40ms at once.
struct AudioBufferPolicy
{
    uint64_t resume_us = 45000;
    uint64_t stable_frames = 0;
    bool rebuffering = true;
    bool trimming = false;
    void starved()
    {
        resume_us = std::min<uint64_t>(90000, resume_us + 10000);
        stable_frames = 0;
        rebuffering = true;
        trimming = false;
    }
    void played(uint64_t frames, uint32_t rate)
    {
        if(!rate) return;
        stable_frames += frames;
        if(stable_frames >= uint64_t(rate) * 8)
        {
            resume_us = std::max<uint64_t>(45000, resume_us - 5000);
            stable_frames = 0;
        }
    }
    uint64_t trim_us(uint64_t backlog_us)
    {
        uint64_t target = std::max<uint64_t>(80000, resume_us + 10000);
        if(backlog_us > 120000) trimming = true;
        if(backlog_us <= target) trimming = false;
        return trimming ? std::min<uint64_t>(2000, backlog_us - target) : 0;
    }
};
#endif

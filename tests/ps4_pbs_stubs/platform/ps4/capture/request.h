// SPDX-License-Identifier: GPL-3.0-only
// Test only: no real encoder request is sent.
#pragma once
#include <stdint.h>
#define PBS_PS4_VIDEO_REQUEST_WORDS 66u
int pbs_ps4_make_video_request_at_bitrate(uint32_t *, unsigned, unsigned, unsigned, unsigned);

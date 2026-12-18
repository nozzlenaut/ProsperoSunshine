// SPDX-License-Identifier: GPL-3.0-only
// Do not send a burst of overdue audio frames after a scheduler stall.
// Rebase the clock when a sample deadline has already passed.
#pragma once
#include <algorithm>
#include <chrono>

namespace prospero {
inline std::chrono::steady_clock::time_point ps4_audio_next_tick(
    std::chrono::steady_clock::time_point previous,
    std::chrono::steady_clock::duration period,
    std::chrono::steady_clock::time_point now) {
    return std::max(previous + period, now);
}
}

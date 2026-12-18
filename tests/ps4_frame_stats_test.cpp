// SPDX-License-Identifier: GPL-3.0-only
#include "video/ps4_frame_stats.hpp"
#include <cassert>
#include <chrono>
#include <iostream>
using namespace prospero;
using namespace std::chrono_literals;

int main() {
    Ps4FrameTiming stats;
    auto now = Ps4FrameTiming::clock::time_point{} + 1h;
    stats.observe(now, 4000, true);
    for (int i = 0; i < 18; ++i) {
        now += 16667us;
        stats.observe(now, 2000, false);
    }
    now += 5ms;
    stats.observe(now, 1000, false);
    now += 125ms;
    stats.observe(now, 8000, false);
    assert(stats.frames == 21 && stats.idrs == 1 && stats.count == 20);
    assert(stats.short_gaps == 1 && stats.long_gaps == 1 && stats.max_us == 125000);
    assert(stats.max_bytes == 8000 && stats.average_us() == 21500);
    assert(stats.p95_us() == 17000);
    stats.reset_window();
    assert(stats.frames == 0 && stats.count == 0 && stats.p95_us() == 0);
    stats.observe(now + 40ms, 1000, false);
    assert(stats.count == 1 && stats.long_gaps == 1 && stats.p95_us() == 40000);
    stats.observe(now + 180ms, 2000, false);
    assert(stats.p95_us() == 140000);
    std::cout << "ps4_frame_stats_test: OK\n";
}

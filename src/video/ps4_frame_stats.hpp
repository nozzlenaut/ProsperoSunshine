// SPDX-License-Identifier: GPL-3.0-only
// Measure delivery cadence at the host's capture boundary. This is NOT the
// encoder's native PTS or the client's display cadence. Use a small fixed
// histogram and preserve the previous read across reporting windows.
#pragma once
#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>

namespace prospero {

struct Ps4FrameTiming {
    using clock = std::chrono::steady_clock;
    // 1 ms histogram, with the last bucket covering gaps above 99 ms.
    static constexpr std::size_t last_bucket = 100;
    std::array<std::uint32_t, last_bucket + 1> gaps{};
    std::uint64_t sum_us = 0, max_us = 0;
    std::uint32_t count = 0, short_gaps = 0, long_gaps = 0, frames = 0, idrs = 0;
    std::size_t max_bytes = 0;

    void observe(clock::time_point at, std::size_t bytes, bool idr) {
        ++frames;
        idrs += idr;
        max_bytes = std::max(max_bytes, bytes);
        if (has_previous_ && at >= previous_) {
            const auto us = static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::microseconds>(at - previous_).count());
            ++count;
            sum_us += us;
            max_us = std::max(max_us, us);
            short_gaps += us < 8000;
            long_gaps += us >= 33334;
            ++gaps[std::min<std::uint64_t>((us + 999) / 1000, last_bucket)];
        }
        previous_ = at;
        has_previous_ = true;
    }

    std::uint64_t average_us() const { return count ? sum_us / count : 0; }

    // Upper bound of the nearest-rank 95th percentile's 1 ms bucket;
    // if it falls into the overflow bucket, report the observed maximum.
    std::uint64_t p95_us() const {
        if (!count) return 0;
        const std::uint64_t rank = (std::uint64_t(count) * 95 + 99) / 100;
        std::uint64_t seen = 0;
        for (std::size_t i = 0; i < gaps.size(); ++i) {
            seen += gaps[i];
            if (seen >= rank) return i == last_bucket ? max_us : i * 1000;
        }
        return max_us;
    }

    void reset_window() {
        gaps.fill(0);
        sum_us = max_us = 0;
        count = short_gaps = long_gaps = frames = idrs = 0;
        max_bytes = 0;
    }

private:
    clock::time_point previous_{};
    bool has_previous_ = false;
};

}  // namespace prospero

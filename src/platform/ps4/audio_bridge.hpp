// SPDX-License-Identifier: GPL-3.0-only
// Bounded circular float buffer between the PS4 capture thread and Sunshine's
// audio mic. PBS delivers interleaved float32 stereo at 48 kHz in [-1,1].
// Capture owns all PBS calls; the mic only accesses this lock-protected ring.
#pragma once
#include <algorithm>
#include <cstddef>
#include <mutex>
#include <vector>

namespace prospero::audio_bridge {

struct State {
    std::mutex mutex;
    std::vector<float> ring;  // fixed storage; no inserts/erases in the hot path
    size_t head = 0;          // index of the oldest sample
    size_t used = 0;          // available samples
    bool active = false;
};

inline State &state() {
    static State s;
    return s;
}

// A nonzero capacity bounds buffered latency. Allocate once per session.
inline void open(size_t cap_samples) {
    State &s = state();
    std::lock_guard<std::mutex> lk(s.mutex);
    s.ring.resize(cap_samples);
    s.head = s.used = 0;
    s.active = cap_samples != 0;
}

inline void close() {
    State &s = state();
    std::lock_guard<std::mutex> lk(s.mutex);
    s.active = false;
    s.head = s.used = 0;
    s.ring.clear();
    s.ring.shrink_to_fit();
}

// Producer: append samples, dropping the oldest if the ring is full.
// Even a single input larger than the ring copies only the newest capacity.
inline void push(const float *samples, size_t count) {
    State &s = state();
    std::lock_guard<std::mutex> lk(s.mutex);
    if (!s.active || count == 0) return;
    const size_t cap = s.ring.size();
    if (count >= cap) {
        std::copy_n(samples + (count - cap), cap, s.ring.data());
        s.head = 0;
        s.used = cap;
        return;
    }
    const size_t overflow = count > cap - s.used ? count - (cap - s.used) : 0;
    s.head = (s.head + overflow) % cap;
    s.used -= overflow;
    const size_t tail = (s.head + s.used) % cap;
    const size_t first = std::min(count, cap - tail);
    std::copy_n(samples, first, s.ring.data() + tail);
    std::copy_n(samples + first, count - first, s.ring.data());
    s.used += count;
}

// Consumer: take exactly count interleaved floats, padding with silence.
inline size_t pull(float *out, size_t count) {
    State &s = state();
    std::lock_guard<std::mutex> lk(s.mutex);
    if (count == 0) return 0;
    const size_t have = std::min(s.used, count);
    if (have) {
        const size_t cap = s.ring.size();
        const size_t first = std::min(have, cap - s.head);
        std::copy_n(s.ring.data() + s.head, first, out);
        std::copy_n(s.ring.data(), have - first, out + first);
        s.head = (s.head + have) % cap;
        s.used -= have;
    }
    std::fill_n(out + have, count - have, 0.0f);
    return have;
}

}  // namespace prospero::audio_bridge

// SPDX-License-Identifier: GPL-3.0-only
// Admission policy for the PS4's already-encoded live H.264 stream. A delta
// frame cannot be discarded independently: after a drop, wait for a fresh IDR
// to reset the decoder's references. Portable so tests can simulate a slow link.
#pragma once
#include <cstddef>

namespace prospero {
class Ps4LiveQueue {
public:
    static constexpr std::size_t max_outstanding = 6; // ~100 ms of 60 fps video

    // The outstanding count includes all packets held by the broadcast thread,
    // not merely the capture's immediate queue. Start at a decodable IDR.
    bool admit(bool idr, std::size_t outstanding) {
        if (outstanding >= max_outstanding) waiting_ = true;
        if (waiting_) {
            if (outstanding > 1 || !idr) return false;
            waiting_ = false;
        }
        return true;
    }

    // The capture backend itself lost reference frames (e.g. a ring overrun).
    void discontinuity() { waiting_ = true; }
    bool waiting() const { return waiting_; }
    // Ask for a new frame once older queued frames have mostly drained.
    bool wants_idr(std::size_t outstanding) const { return waiting_ && outstanding <= 1; }

private:
    bool waiting_ = true;
};
}

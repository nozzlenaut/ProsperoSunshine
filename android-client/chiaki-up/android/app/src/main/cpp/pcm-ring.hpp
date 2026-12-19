// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#ifndef PROSPERO_PCM_RING_HPP
#define PROSPERO_PCM_RING_HPP
#include <atomic>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

// Fixed-size, single producer/single consumer ring. Unlike the previous
// full-chunk queue, partial writes are immediately readable. No callback
// allocations, locks, or published bytes that the audio device cannot read.
template<size_t Capacity>
class PcmRing
{
    static_assert(Capacity && !(Capacity & (Capacity - 1)), "power of two required");
    alignas(64) std::atomic<uint64_t> read_{0};
    alignas(64) std::atomic<uint64_t> write_{0};
    uint8_t data_[Capacity];
public:
    // Only after both producer and consumer have stopped.
    void reset() { read_.store(0); write_.store(0); }

    size_t available() const
    {
        uint64_t read = read_.load(std::memory_order_acquire);
        uint64_t written = write_.load(std::memory_order_acquire);
        return written >= read ? static_cast<size_t>(std::min<uint64_t>(written - read, Capacity)) : 0;
    }

    size_t push(const uint8_t *src, size_t bytes, size_t frame)
    {
        if(!frame) return 0;
        uint64_t w = write_.load(std::memory_order_relaxed);
        uint64_t r = read_.load(std::memory_order_acquire);
        bytes = std::min(bytes, Capacity - static_cast<size_t>(w-r));
        bytes -= bytes % frame;
        size_t offset = static_cast<size_t>(w) & (Capacity-1);
        size_t first = std::min(bytes, Capacity-offset);
        if(first) std::memcpy(data_+offset, src, first);
        if(bytes > first) std::memcpy(data_, src+first, bytes-first);
        write_.store(w+bytes, std::memory_order_release);
        return bytes;
    }

    // A null destination discards old PCM without copying it to a temporary.
    size_t pop(uint8_t *dst, size_t bytes, size_t frame)
    {
        if(!frame) return 0;
        uint64_t r = read_.load(std::memory_order_relaxed);
        uint64_t w = write_.load(std::memory_order_acquire);
        bytes = std::min(bytes, static_cast<size_t>(w-r));
        bytes -= bytes % frame;
        if(dst && bytes)
        {
            size_t offset = static_cast<size_t>(r) & (Capacity-1);
            size_t first = std::min(bytes, Capacity-offset);
            std::memcpy(dst, data_+offset, first);
            if(bytes > first) std::memcpy(dst+first, data_, bytes-first);
        }
        read_.store(r+bytes, std::memory_order_release);
        return bytes;
    }
};
#endif

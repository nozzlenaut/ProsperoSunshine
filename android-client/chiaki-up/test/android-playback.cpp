// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "../android/app/src/main/cpp/frame-pacer.h"
#include "../android/app/src/main/cpp/pcm-ring.hpp"
#include "../android/app/src/main/cpp/audio-buffer-policy.hpp"
#include <cassert>
#include <thread>
#include <array>
#include <iostream>
#include <cstring>

static void test_pacing()
{
    for(uint32_t fps : {30, 60})
    {
        FramePacer p{};
        uint64_t period = 1000000 / fps;
        auto first = frame_pacer_next(&p, 100000, fps);
        assert(first.target_us == 104000);
        auto normal = frame_pacer_next(&p, 100000 + period, fps);
        assert(normal.target_us == first.target_us + period && normal.interval_error_us == 0);
        auto early = frame_pacer_next(&p, 100000 + period * 2 - 2000, fps);
        assert(early.target_us == normal.target_us + period && early.interval_error_us == 2000);
        auto burst = frame_pacer_next(&p, 100000 + period * 2 - 1000, fps);
        assert(burst.resync && burst.target_us <= 100000 + period * 2 - 1000 + FRAME_PACER_MAX_US);
        auto stall = frame_pacer_next(&p, 900000, fps);
        assert(stall.long_gap && stall.resync && stall.target_us == 904000);
        uint64_t now = 900000;
        for(unsigned i=0; i<100000; ++i)
        {
            now += i % 4 == 0 ? 1000 : period;
            uint64_t last = p.last_target_us;
            auto r = frame_pacer_next(&p, now, fps);
            assert(r.target_us >= now && r.target_us <= now + FRAME_PACER_MAX_US);
            assert(r.target_us >= last);
        }
    }
}

static void test_audio_ring()
{
    PcmRing<32> r;
    uint8_t in[32], out[32];
    for(unsigned i=0; i<32; ++i) in[i]=i;
    assert(r.push(in, 12, 4) == 12 && r.available() == 12);
    assert(r.pop(out, 8, 4) == 8 && !memcmp(in, out, 8));
    assert(r.push(in, 32, 4) == 28 && r.available() == 32);
    assert(r.pop(out, 32, 4) == 32 && !memcmp(out, in+8, 4) && !memcmp(out+4, in, 28));
    assert(r.pop(out, 4, 4) == 0);
    assert(r.push(in, 31, 6) == 30);
    assert(r.pop(nullptr, 11, 6) == 6 && r.available() == 24);
    assert(r.pop(out, 24, 6) == 24 && !memcmp(out, in+6, 24));
    r.reset();
    assert(r.available() == 0);

    PcmRing<1024> threaded;
    constexpr uint32_t count = 250000;
    std::thread producer([&] {
        for(uint32_t i=0; i<count; ++i)
            while(!threaded.push(reinterpret_cast<uint8_t*>(&i), sizeof(i), 4)) std::this_thread::yield();
    });
    for(uint32_t i=0; i<count; ++i)
    {
        uint32_t v = 0;
        while(!threaded.pop(reinterpret_cast<uint8_t*>(&v), sizeof(v), 4)) std::this_thread::yield();
        assert(v == i);
    }
    producer.join();
    assert(threaded.available() == 0);
}

static void test_audio_policy()
{
    AudioBufferPolicy p;
    assert(p.resume_us == 45000 && p.trim_us(100000) == 0);
    assert(p.trim_us(150000) == 2000 && p.trim_us(119000) == 2000 && p.trim_us(80000) == 0);
    for(unsigned i=0; i<20; ++i) p.starved();
    assert(p.resume_us == 90000 && p.rebuffering);
    for(unsigned i=0; i<9; ++i) p.played(48000*8, 48000);
    assert(p.resume_us == 45000);
}

int main()
{
    test_pacing();
    test_audio_ring();
    test_audio_policy();
    std::cout << "Android playback: pacing, ring, concurrent ordering, audio policy passed\n";
}

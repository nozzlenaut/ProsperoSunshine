// SPDX-License-Identifier: GPL-3.0-only
#include "platform/ps4/audio_bridge.hpp"
#include <algorithm>
#include <array>
#include <cassert>
#include <deque>
#include <iostream>
#include <random>
using namespace prospero::audio_bridge;

int main() {
    // Exercise a model FIFO with randomized pushes/pulls, including wrap,
    // underflow, overflow, oversized pushes and repeated reopen.
    std::mt19937 rng(12345);
    for (const std::size_t cap : {0u, 1u, 2u, 7u, 64u, 257u}) {
        open(cap);
        std::deque<float> model;
        for (int i = 0; i < 5000; ++i) {
            std::array<float, 300> samples{};
            const auto n = rng() % samples.size();
            if (rng() % 2) {
                for (std::size_t j = 0; j < n; ++j) {
                    samples[j] = static_cast<float>((i * 300 + j) % 1000);
                    model.push_back(samples[j]);
                    if (model.size() > cap) model.pop_front();
                }
                push(samples.data(), n);
            } else {
                const auto expected = std::min(n, model.size());
                assert(pull(samples.data(), n) == expected);
                for (std::size_t j = 0; j < expected; ++j) {
                    assert(samples[j] == model.front());
                    model.pop_front();
                }
                for (std::size_t j = expected; j < n; ++j) assert(samples[j] == 0.0f);
            }
        }
        close();
        float sample = 1.0f;
        push(&sample, 1);
        assert(pull(&sample, 1) == 0 && sample == 0.0f);
    }
    std::cout << "ps4_audio_bridge_test: OK\n";
}

#include "retrogo/audio_output.hpp"
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>

int main() {
    using namespace retrogo;
    assert(audioStartTestTone());
    assert(!audioStartTestTone());
    assert(audioQueued() == 3840);
    unsigned rising[2]{};
    int last = 0;
    for (unsigned i = 0; i < 3840; ++i) {
        int v = int(audioTestNextCode()) - 2048;
        assert(v >= -64 && v <= 64);
        if (i >= 1792 && i < 2048) assert(v == 0);
        if (last <= 0 && v > 0) ++rising[i / 2048];
        last = v;
    }
    assert(rising[0] == 56 && rising[1] == 112);
    assert(audioQueued() == 0 && audioTestNextCode() == 2048);
    audioStop();
    std::array<int16_t, AudioQueueCapacity + 16> input{};
    input.fill(32767);
    // Entering a menu should clear old game samples without floating PA6.
    audioQuiet();
    assert(!audioRunning());
    assert(audioStart());
    assert(audioSubmit(input.data(), input.size()) == AudioQueueCapacity);
    assert(audioTestNextCode() > 2048);
    audioQuiet();
    assert(audioRunning() && audioQueued() == 0);
    for (unsigned i = 0; i < AudioSampleRate; ++i) assert(audioTestNextCode() == 2048);
    assert(audioStartTestTone());
    assert(!audioStartTestTone());
    audioQuiet();
    assert(audioRunning() && audioTestNextCode() == 2048);
    audioStop();

    assert(!audioRunning());
    assert(audioSubmit(input.data(), input.size()) == 0);
    assert(audioStart());
    assert(audioSubmit(nullptr, 10) == 0);
    assert(audioSubmit(input.data(), AudioPrebufferSamples - 1) == AudioPrebufferSamples - 1);
    for (unsigned i = 0; i < 100; ++i) assert(audioTestNextCode() == 2048);
    assert(audioQueued() == AudioPrebufferSamples - 1);
    assert(audioSubmit(input.data(), 1) == 1);
    for (unsigned i = 0; i < AudioPrebufferSamples; ++i) assert(audioTestNextCode() == 2303);
    assert(audioQueued() == 0);
    for (unsigned i = 0; i < 100; ++i) assert(audioTestNextCode() == 2048);

    // Short refill must not break the prebuffer or replay the previous positive sample.
    input.fill(-32768);
    assert(audioSubmit(input.data(), 1) == 1);
    assert(audioTestNextCode() == 2048);
    assert(audioSubmit(input.data(), AudioPrebufferSamples - 1) == AudioPrebufferSamples - 1);
    for (unsigned i = 0; i < AudioPrebufferSamples; ++i) assert(audioTestNextCode() == 1792);
    assert(audioTestNextCode() == 2048);

    // Fill, reject overflow, then consume and refill across the physical ring boundary.
    for (unsigned i = 0; i < input.size(); ++i) input[i] = int16_t(int(i % 511) * 128 - 32768);
    assert(audioSubmit(input.data(), input.size()) == AudioQueueCapacity);
    assert(audioSubmit(input.data(), 1) == 0);
    for (unsigned i = 0; i < 1000; ++i)
        assert(audioTestNextCode() == uint16_t(2048 + int(input[i]) / 128));
    assert(audioSubmit(input.data(), 1000) == 1000);
    for (unsigned i = 1000; i < AudioQueueCapacity; ++i)
        assert(audioTestNextCode() == uint16_t(2048 + int(input[i]) / 128));
    for (unsigned i = 0; i < 1000; ++i)
        assert(audioTestNextCode() == uint16_t(2048 + int(input[i]) / 128));
    assert(audioTestNextCode() == 2048);

    // Stop/restart and repeated start never let stale queued PCM escape.
    assert(audioSubmit(input.data(), AudioPrebufferSamples) == AudioPrebufferSamples);
    assert(audioStart());
    assert(audioQueued() == AudioPrebufferSamples);
    audioStop();
    assert(audioQueued() == 0 && !audioRunning());
    assert(audioStart());
    for (unsigned i = 0; i < 100; ++i) assert(audioTestNextCode() == 2048);
    audioStop();
    audioStop();
    assert(audioTestNextCode() == 2048);

    for (uint32_t hz : {64000000u, 200000000u, 280000000u, 340000000u, 360000000u}) {
        assert(audioTestClock(hz));
        // Model TIM6's real reload pipeline: T0 is latched by EGR, T1 already
        // buffered at start; every IRQ latches the preload and queues T(n+2).
        uint32_t active = audioTestNextReload() + 1;
        uint32_t preload = audioTestNextReload() + 1;
        for (unsigned second = 0; second < 10; ++second) {
            uint64_t ticks = 0;
            for (unsigned sample = 0; sample < AudioSampleRate; ++sample) {
                assert(active >= hz / AudioSampleRate && active <= (hz + AudioSampleRate - 1) / AudioSampleRate);
                assert(active >= 2 && active <= 65536);
                ticks += active;
                active = preload;
                preload = audioTestNextReload() + 1;
            }
            assert(ticks == hz); // Exact elapsed second, also after prior carry.
        }
    }
    assert(!audioTestClock(0));
    assert(!audioTestClock(UINT32_MAX));
    assert(!audioTestClock(2 * AudioSampleRate - 1));
    assert(audioTestClock(2 * AudioSampleRate));
    assert(audioTestClock(65536 * AudioSampleRate));
    assert(!audioTestClock(65536 * AudioSampleRate + 1));
    std::puts("audio_output: prebuffer, levels, FIFO order/overflow, underrun, restart and clock checks passed");
}

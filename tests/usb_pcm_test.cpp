#include "retrogo/usb_pcm.hpp"
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdio>

namespace {
int16_t signal(unsigned i) {
    // Include both signs and large jumps to exercise interpolation at wrap.
    return static_cast<int16_t>(int((i * 193u) % 65536u) - 32768);
}
int16_t reference(unsigned out) {
    // Direct rational mapping from each output sample to its input timestamp.
    const unsigned source = out * 128 / 125;
    const int32_t phase = out * 128 % 125;
    return int16_t(signal(source) + (signal(source + 1) - signal(source)) * phase / 125);
}
}

int main() {
    using namespace retrogo;
    std::array<int16_t, 16> packet;
    auto silence = [&] {
        packet.fill(1234);
        usbAudioFill(packet.data(), packet.size());
        assert(std::all_of(packet.begin(), packet.end(), [](int16_t x) { return x == 0; }));
    };
    std::array<int16_t, 2048> input;
    for (unsigned i = 0; i < input.size(); ++i) input[i] = signal(i);
    usbPcmReset();
    silence();
    assert(usbPcmSubmit(input.data(), 511) == 511);
    silence();
    assert(usbPcmSubmit(input.data() + 511, 1) == 1);
    unsigned next = 512;
    // Submit complete emulated frames in bursts while the host requests one
    // packet every millisecond. Check absolute phase across ring wraparounds.
    for (unsigned ms = 0; ms < 3000; ++ms) {
        if (ms % 17 == 0) {
            const unsigned total = 512 + (ms + 17) * 16384 / 1000;
            const unsigned count = total - next;
            for (unsigned i = 0; i < count; ++i) input[i] = signal(next + i);
            assert(usbPcmSubmit(input.data(), count) == count);
            next = total;
        }
        usbAudioFill(packet.data(), packet.size());
        for (unsigned i = 0; i < packet.size(); ++i)
            assert(packet[i] == reference(ms * packet.size() + i));
    }
    // Emulate pausing with data left, then selecting another ROM. An active
    // capture remains silent until the fresh game has delivered a prebuffer.
    usbPcmReset();
    silence();
    input.fill(-23456);
    assert(usbPcmSubmit(input.data(), input.size()) == input.size());
    assert(usbPcmSubmit(input.data(), 10) == 0);
    usbAudioFill(packet.data(), packet.size());
    for (auto v : packet) assert(v == -23456);
    // Deliberately starve the device, then restart with a different value.
    for (unsigned i = 0; i < 128; ++i) usbAudioFill(packet.data(), packet.size());
    silence();
    input.fill(32100);
    assert(usbPcmSubmit(input.data(), 480) == 480);
    silence();
    assert(usbPcmSubmit(input.data(), 32) == 32);
    usbAudioFill(packet.data(), packet.size());
    for (auto v : packet) assert(v == 32100);
    puts("USB PCM: 48000 samples matched, pause, overflow and underrun passed");
}

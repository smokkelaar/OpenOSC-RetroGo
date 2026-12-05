#include "retrogo/usb_pcm.hpp"
#include "retrogo/core.h"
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

void jitteredCapture(unsigned frameIntervalNs) {
    // Independent emulation and host clocks. The foreground can run a Game
    // Boy frame every 7 ms when catching up, except for regular 48 ms stalls.
    // Each emulation frame generates the exact fractional native sample count.
    using namespace retrogo;
    usbPcmReset();
    unsigned gameFrames = 0, written = 0, received = 0, nextEmulation = 0;
    std::array<int16_t, 280> frame;
    std::array<int16_t, 16> packet;
    auto emulate = [&] {
        const unsigned end = uint64_t(++gameFrames) * 70224 / 256;
        const unsigned count = end - written;
        for (unsigned i = 0; i < count; ++i) frame[i] = signal(written + i);
        assert(usbPcmSubmit(frame.data(), count) == count);
        written = end;
    };
    while (usbPcmNeedsFrame()) emulate();
    uint64_t nextHost = frameIntervalNs;
    for (unsigned ms = 0; ms < 30000; ++ms) {
        while (nextHost <= uint64_t(ms) * 1000000) {
            usbAudioFill(packet.data(), packet.size());
            for (auto sample : packet) assert(sample == reference(received++));
            nextHost += frameIntervalNs;
        }
        if (ms % 997 >= 48 && ms >= nextEmulation && usbPcmNeedsFrame()) {
            emulate();
            nextEmulation = ms + 7;
        }
    }
    assert(received > 470000);
    // Outstanding audio stays bounded even when the host runs fast or slow.
    assert(written - uint64_t(received) * 128 / 125 <= UsbPcmLead + frame.size());
}

void checkpointCapture(unsigned packetIntervalNs) {
    using namespace retrogo;
    // Two checkpoints while Windows consumes an uninterrupted 16 kHz stream.
    // A real sector write may block the foreground. USB IN still runs in IRQ.
    constexpr unsigned costsMs[] = {2, 1, 84, 18, 123, 3, 151, 37, 2, 72};
    constexpr unsigned steps = sizeof costsMs / sizeof costsMs[0];
    usbPcmReset();
    unsigned gameFrames = 0, produced = 0, received = 0, nextFrameMs = 0;
    unsigned completed = 0, step = steps, target = UsbPcmLead;
    std::array<int16_t, 280> frame;
    std::array<int16_t, 16> packet;
    auto emulate = [&] {
        const unsigned end = uint64_t(++gameFrames) * 70224 / 256;
        const unsigned count = end - produced;
        for (unsigned i = 0; i < count; ++i) frame[i] = signal(produced + i);
        assert(usbPcmSubmit(frame.data(), count) == count);
        produced = end;
    };
    while (usbPcmNeedsFrame()) emulate();
    uint64_t nextPacketNs = packetIntervalNs;
    for (unsigned ms = 0; ms < 190000; ++ms) {
        while (nextPacketNs <= uint64_t(ms) * 1000000) {
            usbAudioFill(packet.data(), packet.size());
            for (const auto sample : packet) assert(sample == reference(received++));
            nextPacketNs += packetIntervalNs;
        }
        if (ms == 90000 || ms == 180000) step = 0;
        if (ms < nextFrameMs) continue;
        if (!usbPcmNeedsFrame(target)) continue;
        emulate();
        nextFrameMs = ms + 7;
        if (step < steps) {
            target = std::min(UsbPcmCheckpointLead, target + 64u);
            if (usbPcmQueued() < UsbPcmCheckpointLead - RG_AUDIO_FRAME_CAPACITY) continue;
            nextFrameMs += costsMs[step++];
            if (step == steps) ++completed;
        } else if (target > UsbPcmLead) {
            target = std::max(UsbPcmLead, target - 32u);
        }
    }
    assert(completed == 2);
    assert(received > 3000000);
    assert(usbPcmQueued() <= UsbPcmLead + frame.size());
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
    assert(usbPcmSubmit(input.data(), UsbPcmLead - 1) == UsbPcmLead - 1);
    silence();
    assert(usbPcmSubmit(input.data() + UsbPcmLead - 1, 1) == 1);
    unsigned next = UsbPcmLead;
    // Submit complete emulated frames in bursts while the host requests one
    // packet every millisecond. Check absolute phase across ring wraparounds.
    for (unsigned ms = 0; ms < 3000; ++ms) {
        if (ms % 17 == 0) {
            const unsigned total = UsbPcmLead + (ms + 17) * 16384 / 1000;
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
    unsigned buffered = 0;
    while (const auto accepted = usbPcmSubmit(input.data(), input.size())) buffered += accepted;
    assert(buffered >= UsbPcmCheckpointLead + RG_AUDIO_FRAME_CAPACITY);
    assert(usbPcmSubmit(input.data(), 10) == 0);
    usbAudioFill(packet.data(), packet.size());
    for (auto v : packet) assert(v == -23456);
    // Deliberately starve the device, then restart with a different value.
    for (unsigned i = 0; i < buffered / packet.size() + 1; ++i)
        usbAudioFill(packet.data(), packet.size());
    silence();
    input.fill(32100);
    assert(usbPcmSubmit(input.data(), UsbPcmLead - 32) == UsbPcmLead - 32);
    silence();
    assert(usbPcmSubmit(input.data(), 32) == 32);
    usbAudioFill(packet.data(), packet.size());
    for (auto v : packet) assert(v == 32100);
    jitteredCapture(997000);
    jitteredCapture(1003000);
    checkpointCapture(997000);
    checkpointCapture(1003000);
    puts("USB PCM: interpolation, queue limits, host pacing and four buffered checkpoints passed");
}

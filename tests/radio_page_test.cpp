// Runs the production radio page against a simulated scope input: the capture
// ring, the V/div ranges and the audio sinks are replaced, nothing else.
#include "retrogo/audio_output.hpp"
#include "retrogo/radio.hpp"
#include "retrogo/usb_audio.hpp"
#include "retrogo/usb_pcm.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <vector>

using namespace retrogo;
#define CHECK(condition) do { if (!(condition)) { std::printf("%s:%d: %s\n", __FILE__, __LINE__, #condition); std::exit(1); } } while (0)

namespace {
constexpr unsigned Ranges[] = {20, 40, 50, 100, 200, 500, 1000, 2000, 2500, 5000, 10000};
int8_t *ring = nullptr;
unsigned range = 0, half = 0, rangeChanges = 0, starts = 0;
bool broken = false, usb = false;
RadioInput::Handler handler = nullptr;
uint64_t sample = 0, generatorSamples = 0, usbSamples = 0;
double millivolts = 1, rest = RadioInput::RestCode;

void captureBlock() {
    int8_t *out = ring + half * RadioReceiver::Block;
    const double codes = millivolts / (Ranges[range] * 0.0375); // 0.75 mV per code at 20 mV/div.
    uint32_t noise = uint32_t(sample) * 2654435761u + 1;
    for (unsigned i = 0; i < RadioReceiver::Block; ++i) {
        const double t = double(sample + i) / RadioReceiver::SampleRate;
        noise = noise * 1664525 + 1013904223;
        const double value = rest + double(noise >> 16) / 32768 - 1 +
            codes * (1 + .5 * std::sin(6283.185307 * t)) * std::sin(6.283185307179586 * std::fmod(1008020. * t, 1.0));
        out[i] = int8_t(std::clamp(std::lround(value), -128l, 127l));
    }
    sample += RadioReceiver::Block;
    half ^= 1;
    handler(out);
}
}

namespace retrogo {
bool RadioInput::start(int8_t *memory, unsigned index, Handler callback) {
    ring = memory; ::range = index; handler = callback; broken = false; ++starts;
    return true;
}
void RadioInput::stop() { ring = nullptr; }
bool RadioInput::range(unsigned index) { ::range = index; ++rangeChanges; return true; }
unsigned RadioInput::millivolts(unsigned index) { return Ranges[index]; }
uint32_t RadioInput::gaps() { return 0; }
unsigned RadioInput::load() { return 0; }
bool RadioInput::failed() { return broken; }
void audioQuiet() {}
unsigned audioSubmit(const int16_t *, unsigned count) { generatorSamples += count; return count; }
void usbPcmReset() {}
unsigned usbPcmSubmit(const int16_t *, unsigned count) { usbSamples += count; return count; }
bool usbAudioStreaming() { return usb; }
}

int main() {
    alignas(32) static uint8_t samples[Radio::SampleMemory];
    static RadioSpectrum::Memory workspace;
    static uint16_t pixels[RG_FRAME_PIXELS];
    static Radio radio;
    Canvas canvas(pixels);
    uint32_t now = 1000;
    const auto run = [&](double seconds, uint32_t pressed = 0) {
        const unsigned blocks = std::max(1u, unsigned(seconds / .004096));
        for (unsigned n = 0; n < blocks && radio.running(); ++n) {
            captureBlock();
            now += 4;
            radio.keys(n ? 0 : pressed, n ? 0 : pressed, now);
            if (radio.poll(now)) radio.draw(canvas, "", "");
        }
    };
    Radio::Settings settings;
    settings.hz = 1008000;
    settings.band = 3;
    settings.volume = 60;
    CHECK(radio.start(samples, workspace, settings));
    run(1);
    CHECK(generatorSamples == 0 && usbSamples == 0); // Silent until asked.
    radio.sound(true);
    usb = true;
    run(1);
    CHECK(generatorSamples > 15000 && usbSamples == generatorSamples);
    CHECK(range == 0);

    // A strong antenna signal steps the range up until it fits, once.
    millivolts = 300;
    run(3);
    const unsigned fitted = range;
    std::printf("300 mV carrier: %u mV/div\n", Ranges[fitted]);
    CHECK(300 * 1.5 / (Ranges[fitted] * .0375) < 38 * 1.05 && fitted <= 6);
    rangeChanges = 0;
    run(8);
    CHECK(rangeChanges == 0);
    CHECK(radio.stop().hz > 1007900);
    CHECK(radio.start(samples, workspace, settings));
    range = 0;
    millivolts = 300;
    run(3);
    // And comes back down when it is gone, without hunting.
    millivolts = 1;
    run(30);
    CHECK(range == 0);
    rangeChanges = 0;
    run(8);
    CHECK(rangeChanges == 0);

    // Unexpected offset calibration must not push the range up.
    rest = 5;
    run(4);
    CHECK(range == 0);
    rest = RadioInput::RestCode;

    // A DMA fault restarts the capture and the radio plays on.
    const unsigned before = starts;
    broken = true;
    run(1);
    CHECK(starts == before + 1 && radio.running());

    // The low band needs eight blocks per record; volume and mode are kept.
    settings = radio.stop();
    CHECK(!radio.running());
    CHECK(settings.volume == 60 && settings.band == 3 && settings.mode == 0);
    CHECK(settings.hz > 1008000 && settings.hz < 1008040);
    CHECK(radio.start(samples, workspace, settings));
    run(.1, 1u << RG_F4_KEY);
    run(.1, 1u << RG_F1_KEY); // ALL
    run(2, 1u << RG_F1_KEY);  // VLF/LF
    run(.1, 1u << RG_HOLD_KEY);
    settings = radio.stop();
    CHECK(settings.band == 1 && settings.mode == 1 && settings.volume == 70 && settings.hz <= 160000);
    std::puts("Radio page tests passed");
}

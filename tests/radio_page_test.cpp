// Runs the production radio page against a simulated scope input: the capture
// ring, the V/div ranges and the audio sinks are replaced, nothing else. An
// optional argument is a directory for rendered screens (PPM).
#include "dcf77_encoder.hpp"
#include "retrogo/audio_output.hpp"
#include "retrogo/radio.hpp"
#include "retrogo/usb_audio.hpp"
#include "retrogo/usb_pcm.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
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
constexpr time_t Christmas = 1798156740; // 24 December 2026, 23:59:00 on a CET clock.
bool dcf77 = false;
uint64_t dcf77From = 0; // Sample number of that moment.

// DCF77: the carrier drops to 15% for 0.1 or 0.2 s at the start of a second.
double dcf77Level(uint64_t at) {
    static uint8_t bits[60];
    static time_t encoded = 0;
    const uint64_t since = at - dcf77From;
    const time_t now = Christmas + time_t(since / RadioReceiver::SampleRate);
    if (now / 60 + 1 != encoded) { encoded = now / 60 + 1; encode(encoded * 60, false, bits); }
    const unsigned second = unsigned(now % 60);
    const double into = double(since % RadioReceiver::SampleRate) / RadioReceiver::SampleRate;
    return second < 59 && into < (bits[second] ? .2 : .1) ? .15 : 1;
}

void captureBlock() {
    int8_t *out = ring + half * RadioReceiver::Block;
    const double codes = millivolts / (Ranges[range] * 0.0375); // 0.75 mV per code at 20 mV/div.
    uint32_t noise = uint32_t(sample) * 2654435761u + 1;
    if (dcf77) {
        static float wave[1600]; // 31 periods of 77.5 kHz.
        if (wave[1] == 0)
            for (unsigned i = 0; i < 1600; ++i) wave[i] = float(std::sin(6.283185307179586 * 31 * i / 1600));
        float level = 0;
        for (unsigned i = 0; i < RadioReceiver::Block; ++i) {
            if (i % 256 == 0) level = float(codes * dcf77Level(sample + i));
            noise = noise * 1664525 + 1013904223;
            const float value = float(rest) + float(noise >> 16) / 32768 - 1 + level * wave[(sample + i) % 1600];
            out[i] = int8_t(std::clamp(value + 128.5f, 0.f, 255.f)) - 128;
        }
        sample += RadioReceiver::Block;
        half ^= 1;
        handler(out);
        return;
    }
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

int main(int argc, char **argv) {
    const char *pictures = argc > 1 ? argv[1] : nullptr;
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

    // DCF77 near the noise: the seconds, then the time and date, past midnight.
    dcf77 = true;
    dcf77From = sample;
    millivolts = .02; // About as weak as the station search can find.
    settings.hz = 77000;
    settings.band = 1;
    CHECK(radio.start(samples, workspace, settings));
    CHECK(!radio.timeSignal());
    run(1, 1u << RG_RIGHT_KEY);
    CHECK(radio.timeSignal());
    const auto wait = [&](double seconds) { run(seconds - double(sample - dcf77From) / RadioReceiver::SampleRate); };
    const auto picture = [&](const char *name) {
        radio.draw(canvas, "BAT 82%  3.95 V", "");
        if (!pictures) return;
        std::FILE *file = std::fopen((std::string(pictures) + "/" + name + ".ppm").c_str(), "wb");
        CHECK(file);
        std::fprintf(file, "P6 320 240 255\n");
        for (auto p : pixels) {
            const unsigned char rgb[] = {uint8_t((p >> 11) << 3), uint8_t((p >> 5 & 63) << 2), uint8_t((p & 31) << 3)};
            std::fwrite(rgb, 1, 3, file);
        }
        std::fclose(file);
    };
    wait(30.5);
    CHECK(radio.timeSignal() && radio.timeSignal()->pulses && !radio.timeSignal()->valid);
    picture("dcf77-waiting");
    wait(100.5);
    CHECK(radio.timeSignal()->minute && radio.timeSignal()->second == 40 && !radio.timeSignal()->valid);
    picture("dcf77-reading");
    wait(182.5);
    const auto *clock = radio.timeSignal();
    CHECK(clock && clock->valid && clock->confirmed && clock->second == 2);
    CHECK(clock->time.hour == 0 && clock->time.minute == 2 && clock->time.day == 25 && clock->time.month == 12);
    CHECK(clock->time.year == 26 && clock->time.weekday == 5 && !clock->time.summer);
    wait(230.5);
    CHECK(clock->valid && clock->second == 50);
    picture("dcf77-time");
    // A strong carrier: scrolling away returns to the spectrum and stays there.
    millivolts = .5;
    run(8);
    run(1, 1u << RG_LEFT_KEY);
    CHECK(!radio.timeSignal());
    CHECK(radio.stop().hz == 76000);
    std::puts("Radio page tests passed");
}

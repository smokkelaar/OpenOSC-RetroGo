// Feeds synthetic antenna signals through the production receiver, spectrum
// and tuner. An optional argument is a directory for rendered screens (PPM).
#include "retrogo/radio_receiver.hpp"
#include "retrogo/radio_tuner.hpp"
#include "retrogo/radio_view.hpp"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <future>
#include <memory>
#include <random>
#include <string>
#include <vector>

using namespace retrogo;
namespace {
constexpr double Tau = 6.283185307179586;
#define CHECK(condition) do { if (!(condition)) { std::printf("%s:%d: %s\n", __FILE__, __LINE__, #condition); std::exit(1); } } while (0)

struct Station { double hz, codes, depth, tone; };

class Antenna {
public:
    std::vector<Station> stations;
    double noise = 0.6, rest = 40;
    void block(int8_t *out) {
        for (unsigned i = 0; i < RadioReceiver::Block; ++i) {
            const double t = double(sample_ + i) / RadioReceiver::SampleRate;
            double value = rest + noise * normal_(random_);
            for (const auto &s : stations)
                value += s.codes * (1 + s.depth * std::sin(Tau * s.tone * t)) * std::sin(Tau * std::fmod(s.hz * t, 1.0));
            out[i] = int8_t(std::clamp(std::lround(value), -128l, 127l));
        }
        sample_ += RadioReceiver::Block;
    }
private:
    uint64_t sample_ = 0;
    std::mt19937 random_{1};
    std::normal_distribution<double> normal_;
};

// Power at one audio frequency against everything else, in dB.
double toneRatio(const std::vector<int16_t> &pcm, double hz, double *amplitude = nullptr) {
    double s = 0, c = 0, power = 0, mean = 0;
    for (auto v : pcm) mean += v;
    mean /= double(pcm.size());
    for (size_t i = 0; i < pcm.size(); ++i) {
        const double v = pcm[i] - mean, a = Tau * hz * double(i) / 16384;
        s += v * std::sin(a);
        c += v * std::cos(a);
        power += v * v;
    }
    const double n = double(pcm.size()), tone = 2 * (s * s + c * c) / n;
    if (amplitude) *amplitude = 2 * std::sqrt(s * s + c * c) / n;
    return 10 * std::log10(tone / std::max(power - tone, 1e-9));
}

struct Radio {
    Antenna antenna;
    RadioReceiver receiver;
    RadioLowBand low;
    RadioSpectrum spectrum;
    RadioTuner tuner;
    std::unique_ptr<RadioSpectrum::Memory> memory = std::make_unique<RadioSpectrum::Memory>();
    int8_t samples[RadioReceiver::Block];
    int16_t fine[RadioSpectrum::Samples];
    unsigned blocks = 0, fineCount = 0;
    std::vector<int16_t> pcm;

    Radio() { receiver.reset(); low.initialize(); spectrum.initialize(*memory); }
    void tune() {
        RadioReceiver::Channel channel;
        RadioReceiver::prepare(tuner.frequency(), tuner.tracking(), channel, tuner.correctionLimit());
        receiver.tune(channel);
    }
    uint32_t now() const { return uint32_t(blocks * 4.096); }
    void begin(double hz, unsigned band) { tuner.begin(hz, band, now()); tune(); }
    void step(uint32_t pressed = 0, uint32_t held = 0) {
        antenna.block(samples);
        int16_t out[RadioReceiver::MaxAudio];
        const unsigned count = receiver.process(samples, out);
        CHECK(count >= 67 && count <= 68);
        pcm.insert(pcm.end(), out, out + count);
        if (tuner.fine()) {
            low.process(samples, fine + fineCount);
            if ((fineCount += RadioLowBand::Output) == RadioSpectrum::Samples) {
                spectrum.add(fine, RadioLowBand::Scale, 500000);
                fineCount = 0;
            }
        } else if (blocks % 16 == 0) {
            spectrum.add(samples, 4e6f);
        }
        ++blocks;
        if (tuner.poll(pressed, held | pressed, now(), spectrum)) tune();
        if (pressed & RadioTuner::Band) { spectrum.clear(); fineCount = 0; }
    }
    void run(double seconds) { for (int n = int(seconds / 0.004096); n > 0; --n) step(); }
    void picture(const char *directory, const char *name, RadioMode mode = RadioMode::Am) {
        if (!directory) return;
        std::vector<uint16_t> pixels(RG_FRAME_PIXELS);
        Canvas canvas(pixels.data());
        RadioStatus status;
        status.hz = tuner.tracking() ? receiver.frequency() : tuner.frequency();
        status.locked = receiver.locked();
        status.sound = true;
        status.mode = mode;
        status.volume = 80;
        status.load = 25;
        status.battery = "BAT 82%  3.95 V";
        drawRadio(canvas, tuner, spectrum, status);
        std::FILE *file = std::fopen((std::string(directory) + "/" + name + ".ppm").c_str(), "wb");
        CHECK(file);
        std::fprintf(file, "P6 320 240 255\n");
        for (auto p : pixels) {
            const unsigned char rgb[] = {uint8_t((p >> 11) << 3), uint8_t((p >> 5 & 63) << 2), uint8_t((p & 31) << 3)};
            std::fwrite(rgb, 1, 3, file);
        }
        std::fclose(file);
    }
};

void mediumWave(const char *pictures) {
    Radio radio;
    // 20 ppm clock error, so no carrier is where the dial says.
    const double error = 1 + 20e-6;
    radio.antenna.stations = {{747000 * error, 6, .5, 400}, {1008000 * error, 2, .5, 1000}, {1017000 * error, 8, .6, 600},
                              {1395000 * error, .7, .5, 800}, {1300700, 1.5, 0, 0}, {1647300, 1, .5, 500}};
    radio.begin(1000000, 3);
    radio.run(1.5);
    CHECK(radio.tuner.state() == RadioTuner::State::Empty); // 1000 kHz has nothing within reach.
    radio.step(RadioTuner::Right);                          // One raster step to 1008.
    CHECK(radio.tuner.frequency() == 1008000);
    radio.run(1);
    CHECK(radio.tuner.state() == RadioTuner::State::Tuned);
    CHECK(radio.receiver.locked());
    std::printf("1008 kHz: %.2f Hz off\n", radio.receiver.frequency() - 1008000 * error);
    CHECK(std::fabs(radio.receiver.frequency() - 1008000 * error) < 3);
    radio.pcm.clear();
    radio.run(1);
    double amplitude, ratio = toneRatio(radio.pcm, 1000, &amplitude);
    std::printf("2 codes beside a station of 8 on the next channel: audio %.1f dB, amplitude %.0f\n", ratio, amplitude);
    CHECK(ratio > 18 && amplitude > 8000);
    radio.picture(pictures, "medium-wave");

    // Station keys visit every broadcast carrier in order and skip the
    // unmodulated interference at 1300.7 kHz, but not a station above the band.
    for (double expected : {1017000 * error, 1395000 * error, 1647300.0}) {
        radio.step(RadioTuner::Up);
        CHECK(std::fabs(radio.tuner.frequency() - expected) < 60);
        radio.run(1.2);
        CHECK(radio.receiver.locked());
        CHECK(std::fabs(radio.receiver.frequency() - expected) < 5);
    }
    radio.step(RadioTuner::Down);
    CHECK(std::fabs(radio.tuner.frequency() - 1395000 * error) < 60);
    // Holding a key scrolls on.
    const double from = radio.tuner.frequency();
    radio.step(RadioTuner::Left);
    for (int n = 0; n < 250; ++n) radio.step(0, RadioTuner::Left);
    CHECK(radio.tuner.frequency() < from - 80000);
    CHECK(!radio.receiver.locked());
    // One step always leaves a tuned station, in both directions.
    radio.begin(1008000, 3);
    radio.run(1);
    CHECK(radio.receiver.locked());
    radio.step(RadioTuner::Left);
    CHECK(radio.tuner.frequency() == 999000);
}

void allBands(const char *pictures) {
    Radio radio;
    radio.antenna.stations = {{77500, 1.5, 0, 0}, {162000, 1.2, 0, 0}, {234000, 3, .5, 300}, {747000, 5, .5, 400}, {1008000, 2, .5, 1000}, {1422000, 4, .4, 700}};
    radio.begin(747000, 0);
    radio.run(1.5);
    CHECK(radio.receiver.locked());
    radio.picture(pictures, "all-bands");
}

void lowFrequencies(const char *pictures) {
    Radio radio;
    // DCF77, other time signals, VLF and a strong medium wave station that
    // must not fold into the low band.
    radio.antenna.stations = {{77500.4, 1, 0, 0}, {60000, .3, 0, 0}, {23400, .8, 0, 0}, {19580, .4, 0, 0}, {129100, .5, 0, 0}, {1008000, 8, .5, 1000}};
    radio.begin(76000, 1);
    radio.receiver.mode(RadioMode::Tone);
    radio.run(1);
    for (unsigned i = 0; i < radio.spectrum.signals(); ++i)
        std::printf("low signal %.1f Hz, %.0f dB\n", radio.spectrum.signal(i).hz, radio.spectrum.signal(i).strength);
    CHECK(radio.spectrum.signals() == 5);
    CHECK(radio.tuner.state() == RadioTuner::State::Empty);
    radio.step(RadioTuner::Up);
    radio.run(1.5);
    CHECK(radio.receiver.locked());
    CHECK(std::fabs(radio.receiver.frequency() - 77500.4) < 1);
    radio.pcm.clear();
    radio.run(1);
    CHECK(toneRatio(radio.pcm, 700) > 15);
    radio.picture(pictures, "low-frequencies", RadioMode::Tone);
    // A step to either side leaves the station.
    radio.step(RadioTuner::Right);
    radio.run(1);
    CHECK(radio.tuner.frequency() == 79000 && radio.tuner.state() == RadioTuner::State::Empty);
    // The band key keeps the station, then clamps into medium wave.
    radio.step(RadioTuner::Band);
    CHECK(radio.tuner.bandIndex() == 2 && radio.tuner.frequency() == 140000);
}

void fixedStops() {
    // Nothing is received: the known signals can still be tuned to.
    Radio radio;
    radio.begin(76000, 1);
    radio.run(1);
    CHECK(radio.tuner.state() == RadioTuner::State::Empty);
    for (double expected : {77000., 77500., 78000.}) {
        radio.step(RadioTuner::Right);
        CHECK(radio.tuner.frequency() == expected);
    }
    radio.step(RadioTuner::Left);
    CHECK(radio.tuner.frequency() == 77500);
    radio.run(6);
    CHECK(radio.tuner.frequency() == 77500 && radio.tuner.tracking() && !radio.receiver.locked());
    CHECK(std::fabs(radio.receiver.correction()) <= 4);
    radio.step(RadioTuner::Up);
    CHECK(std::fabs(radio.tuner.frequency() - 129100) < 1);
    radio.step(RadioTuner::Down);
    CHECK(radio.tuner.frequency() == 77500);
    // Interference beside DCF77 does not pull the receiver away.
    radio.antenna.stations = {{77750, 1, 0, 0}};
    radio.run(6);
    CHECK(radio.tuner.frequency() == 77500 && std::fabs(radio.receiver.correction()) <= 4);
    // The same stops in the view of all bands.
    Radio wide;
    wide.begin(77000, 0);
    wide.run(.5);
    wide.step(RadioTuner::Right);
    CHECK(wide.tuner.frequency() == 77500);
    wide.run(1);
    CHECK(wide.tuner.tracking());
}

void noiseOnly() {
    Radio radio;
    radio.begin(1008000, 3);
    radio.run(3);
    CHECK(radio.spectrum.signals() == 0);
    CHECK(radio.tuner.state() == RadioTuner::State::Empty);
    CHECK(!radio.receiver.locked());
    const double old = radio.tuner.frequency();
    radio.step(RadioTuner::Up);
    CHECK(radio.tuner.frequency() == old);
}

void crowdedBand() {
    // More interference carriers than the list holds: the station stays in it.
    Radio radio;
    for (unsigned n = 0; n < 60; ++n) radio.antenna.stations.push_back({200400.0 + n * 9000, .12, 0, 0});
    radio.antenna.stations.push_back({1395000, 2, .5, 500});
    radio.begin(747000, 0);
    radio.run(.5);
    CHECK(radio.spectrum.signals() == RadioSpectrum::MaxSignals);
    CHECK(radio.spectrum.nearest(1395000, 100));
}

void sensitivity() {
    // Carrier peak in ADC codes; one code is about 0.75 mV at 20 mV/div.
    for (double codes : {.2, .4, 1.3, 4.}) {
        Radio radio;
        radio.antenna.stations = {{1008020, codes, .5, 1000}};
        radio.begin(1008000, 3);
        radio.run(2);
        radio.pcm.clear();
        const bool locked = radio.receiver.locked();
        radio.run(1);
        std::printf("carrier %.1f codes: %s, audio %.1f dB\n", codes, locked ? "locked" : "not locked", toneRatio(radio.pcm, 1000));
        CHECK(locked);
    }
}

void sampleCount() {
    // 15625 blocks are 64 seconds: exactly 64 * 16384 PCM samples, no drift.
    RadioReceiver receiver;
    receiver.reset();
    static int8_t silence[RadioReceiver::Block]{};
    int16_t pcm[RadioReceiver::MaxAudio];
    uint64_t total = 0;
    for (unsigned n = 0; n < 15625; ++n) total += receiver.process(silence, pcm);
    CHECK(total == 64 * 16384);
}
}

int main(int argc, char **argv) {
    const char *pictures = argc > 1 ? argv[1] : nullptr;
    std::vector<std::future<void>> scenarios; // Each has its own radio.
    scenarios.push_back(std::async(std::launch::async, sampleCount));
    scenarios.push_back(std::async(std::launch::async, noiseOnly));
    scenarios.push_back(std::async(std::launch::async, fixedStops));
    scenarios.push_back(std::async(std::launch::async, crowdedBand));
    scenarios.push_back(std::async(std::launch::async, sensitivity));
    scenarios.push_back(std::async(std::launch::async, mediumWave, pictures));
    scenarios.push_back(std::async(std::launch::async, allBands, pictures));
    scenarios.push_back(std::async(std::launch::async, lowFrequencies, pictures));
    for (auto &scenario : scenarios) scenario.get();
    std::puts("Radio tests passed");
}

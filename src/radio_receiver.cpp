#include "retrogo/radio_receiver.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#if defined(__ARM_FEATURE_DSP)
#include <arm_acle.h>
#endif

namespace retrogo {
namespace {
constexpr float Pi = 3.14159265358979f;

inline uint32_t word(const void *source) {
    uint32_t value;
    std::memcpy(&value, source, sizeof value);
    return value;
}
#if defined(__ARM_FEATURE_DSP)
inline uint32_t evenBytes(uint32_t value) { return uint32_t(__sxtb16(value)); }
inline uint32_t oddBytes(uint32_t value) { return uint32_t(__sxtb16(value >> 8 | value << 24)); }
inline int32_t dual(uint32_t a, uint32_t b, int32_t sum) { return __smlad(a, b, sum); }
#else
// Portable equivalents of SXTB16 and SMLAD for the host tests.
inline uint32_t evenBytes(uint32_t value) {
    return uint32_t(uint16_t(int8_t(value))) | uint32_t(uint16_t(int8_t(value >> 16))) << 16;
}
inline uint32_t oddBytes(uint32_t value) { return evenBytes(value >> 8); }
inline int32_t dual(uint32_t a, uint32_t b, int32_t sum) {
    return sum + int32_t(int16_t(a)) * int16_t(b) + int32_t(int16_t(a >> 16)) * int16_t(b >> 16);
}
#endif

// Three cascaded averages put triple zeros on every multiple of 125 kHz from
// the carrier: exactly where decimation would fold other stations onto it.
unsigned cascade(float (&out)[96]) {
    int count[96]{};
    for (unsigned a = 0; a < 32; ++a)
        for (unsigned b = 0; b < 32; ++b)
            for (unsigned c = 0; c < 32; ++c) ++count[a + b + c];
    for (unsigned i = 0; i < 96; ++i) out[i] = float(count[i]) / 32768;
    return 94;
}
constexpr float TapScale = 1300000; // The largest tap (0.0235) stays inside 16 bits.

void lowPass(float *taps, unsigned count, float cutoff, float rate) {
    float sum = 0;
    for (unsigned i = 0; i < count; ++i) {
        const float x = float(i) - float(count - 1) / 2;
        const float phase = 2 * Pi * cutoff / rate * x;
        const float window = 0.54f - 0.46f * std::cos(2 * Pi * float(i) / float(count - 1));
        taps[i] = window * std::sin(phase) / phase; // An even count never samples x = 0.
        sum += taps[i];
    }
    for (unsigned i = 0; i < count; ++i) taps[i] /= sum;
}

inline void correlate(const int8_t *samples, const int16_t *taps, int32_t (&out)[2]) {
    int32_t i = 0, q = 0;
#pragma GCC unroll 8
    for (unsigned group = 0; group < RadioReceiver::Channel::Taps / 4; ++group) {
        const uint32_t four = word(samples);
        const uint32_t even = evenBytes(four), odd = oddBytes(four);
        i = dual(even, word(taps), i);
        q = dual(even, word(taps + 2), q);
        i = dual(odd, word(taps + 4), i);
        q = dual(odd, word(taps + 6), q);
        samples += 4;
        taps += 8;
    }
    out[0] = i;
    out[1] = q;
}
}

void RadioReceiver::prepare(double hz, bool track, Channel &out) {
    out.hz = hz = std::clamp(hz, double(MinimumHz), double(MaximumHz));
    out.track = track;
    float shape[Channel::Taps];
    cascade(shape);
    for (unsigned n = 0; n < Channel::Taps; ++n) {
        const double cycles = hz * n / SampleRate;
        const float angle = 2 * Pi * float(cycles - std::floor(cycles));
        const unsigned slot = n / 4 * 8 + (n & 1) * 4 + (n >> 1 & 1);
        out.taps[slot] = int16_t(std::lround(shape[n] * TapScale * std::cos(angle)));
        out.taps[slot + 2] = int16_t(std::lround(-shape[n] * TapScale * std::sin(angle)));
    }
}

void RadioReceiver::reset() {
    *this = RadioReceiver();
    lowPass(filter_[0], FilterTaps, 4500, IfRate);
    lowPass(filter_[1], FilterTaps, 2500, IfRate);
    beatStepCos_ = std::cos(2 * Pi * 700 / AudioRate);
    beatStepSin_ = std::sin(2 * Pi * 700 / AudioRate);
}

void RadioReceiver::tune(const Channel &channel) {
    channel_ = channel;
    offset_ = error_ = meanI_ = meanQ_ = 0;
    carrierPower_ = totalPower_ = 0;
    gain_ = 0;
    settled_ = 0;
    locked_ = false;
    retuneOscillator();
}

void RadioReceiver::mode(RadioMode mode) { mode_ = mode; }

float RadioReceiver::blockCarrier() const { return std::sqrt(meanI_ * meanI_ + meanQ_ * meanQ_); }

void RadioReceiver::retuneOscillator() {
    // The band-pass restarts its oscillator every 32 samples. Continue the
    // phase here, where a small correction costs nothing.
    const double cycles = (channel_.hz + offset_) * Decimation / SampleRate;
    const float angle = 2 * Pi * float(cycles - std::floor(cycles));
    stepCos_ = std::cos(angle);
    stepSin_ = -std::sin(angle);
}

inline void RadioReceiver::rotate(const int32_t (&raw)[2], unsigned index) {
    constexpr float Unit = 1 / TapScale;
    const float i = float(raw[0]) * Unit, q = float(raw[1]) * Unit;
    inI_[FilterTaps + index] = i * cos_ - q * sin_;
    inQ_[FilterTaps + index] = i * sin_ + q * cos_;
    const float next = cos_ * stepCos_ - sin_ * stepSin_;
    sin_ = cos_ * stepSin_ + sin_ * stepCos_;
    cos_ = next;
}

unsigned RadioReceiver::process(const int8_t *samples, int16_t *pcm) {
    int32_t raw[2];
    unsigned index = 0;
    std::memcpy(joined_ + Overlap, samples, Overlap);
    for (; index < Overlap / Decimation; ++index) {
        correlate(joined_ + index * Decimation, channel_.taps, raw);
        rotate(raw, index);
    }
    for (; index < IfBlock; ++index) {
        correlate(samples + index * Decimation - Overlap, channel_.taps, raw);
        rotate(raw, index);
    }
    std::memcpy(joined_, samples + Block - Overlap, Overlap);
    const float normal = 1.5f - 0.5f * (cos_ * cos_ + sin_ * sin_);
    cos_ *= normal;
    sin_ *= normal;

    float audioI[AudioBlock], audioQ[AudioBlock];
    const float *taps = filter_[mode_ == RadioMode::Am ? 0 : 1];
    float sumI = 0, sumQ = 0, power = 0;
    for (unsigned n = 0; n < AudioBlock; ++n) {
        const float *i = inI_ + (n + 1) * AudioDecimation, *q = inQ_ + (n + 1) * AudioDecimation;
        float outI = 0, outQ = 0;
#pragma GCC unroll 4
        for (unsigned k = 0; k < FilterTaps; k += 4) {
            outI += taps[k] * i[k] + taps[k + 1] * i[k + 1] + taps[k + 2] * i[k + 2] + taps[k + 3] * i[k + 3];
            outQ += taps[k] * q[k] + taps[k + 1] * q[k + 1] + taps[k + 2] * q[k + 2] + taps[k + 3] * q[k + 3];
        }
        audioI[n] = outI;
        audioQ[n] = outQ;
        sumI += outI;
        sumQ += outQ;
        power += outI * outI + outQ * outQ;
    }
    std::memcpy(inI_, inI_ + IfBlock, FilterTaps * sizeof(float));
    std::memcpy(inQ_, inQ_ + IfBlock, FilterTaps * sizeof(float));
    track(sumI / AudioBlock, sumQ / AudioBlock, power / AudioBlock);

    // The first two blocks after tuning still contain the previous station.
    if (settled_ < 1000) ++settled_;
    const bool tone = mode_ == RadioMode::Tone;
    const float target = settled_ < 3 ? 0.f : tone || locked_ ? 1.f : 0.3f;
    const float smoothing = tone ? 1 / (2 * AudioRate) : 1 / (0.15f * AudioRate);
    unsigned count = 0;
    for (unsigned n = 0; n < AudioBlock; ++n) {
        const float envelope = std::sqrt(audioI[n] * audioI[n] + audioQ[n] * audioQ[n]);
        if (settled_ <= 3) level_ += (envelope - level_) * 0.1f;
        else level_ += (envelope - level_) * smoothing;
        const float reference = std::max(level_, 0.002f);
        gain_ += (target - gain_) * 0.002f;
        float value;
        if (tone) {
            value = 0.5f * (audioI[n] * beatCos_ - audioQ[n] * beatSin_) / reference;
            const float next = beatCos_ * beatStepCos_ - beatSin_ * beatStepSin_;
            beatSin_ = beatCos_ * beatStepSin_ + beatSin_ * beatStepCos_;
            beatCos_ = next;
        } else {
            value = envelope / reference - 1;
        }
        recent_[0] = recent_[1];
        recent_[1] = recent_[2];
        recent_[2] = recent_[3];
        recent_[3] = std::clamp(value * gain_ * 22000.f, -32000.f, 32000.f);
        // 15625 input samples make exactly 16384 output samples. Both rates
        // come from the same PLL, so the audio queue never drifts.
        while (phase_ < 16384) {
            const float t = float(phase_) / 16384;
            const float a = recent_[0], b = recent_[1], c = recent_[2], d = recent_[3];
            const float y = b + 0.5f * t * (c - a + t * (2 * a - 5 * b + 4 * c - d + t * (3 * (b - c) + d - a)));
            pcm[count++] = int16_t(std::clamp(y, -32767.f, 32767.f));
            phase_ += 15625;
        }
        phase_ -= 16384;
    }
    const float beat = 1.5f - 0.5f * (beatCos_ * beatCos_ + beatSin_ * beatSin_);
    beatCos_ *= beat;
    beatSin_ *= beat;
    return count;
}

void RadioReceiver::track(float i, float q, float power) {
    // Averaging one 4 ms block leaves the carrier and little of the programme.
    // Its phase step to the next block measures the tuning error, +-122 Hz.
    constexpr float BlockSeconds = float(Block) / SampleRate;
    const float real = i * meanI_ + q * meanQ_, imaginary = q * meanI_ - i * meanQ_;
    meanI_ = i;
    meanQ_ = q;
    if (settled_ < 3) return;
    carrierPower_ += (i * i + q * q - carrierPower_) * 0.05f;
    totalPower_ += (power - totalPower_) * 0.05f;
    const bool present = carrierPower_ > 0.2f * totalPower_ && totalPower_ > 0;
    if (!channel_.track || !present || (real == 0 && imaginary == 0)) {
        locked_ = false;
        return;
    }
    const float error = std::atan2(imaginary, real) / (2 * Pi * BlockSeconds);
    error_ += (error - error_) * 0.1f;
    offset_ = std::clamp(offset_ + error * 0.05f, -400.f, 400.f);
    retuneOscillator();
    if (settled_ > 40) locked_ = std::fabs(error_) < (locked_ ? 12.f : 5.f);
}

void RadioLowBand::initialize() {
    float shape[Taps];
    lowPass(shape, Taps, 245000, RadioReceiver::SampleRate);
    std::memset(joined_, 0, sizeof joined_);
    for (unsigned n = 0; n < Taps; ++n) {
        const unsigned slot = n / 4 * 4 + (n & 1) * 2 + (n >> 1 & 1);
        taps_[slot] = int16_t(std::lround(shape[n] * 65536));
    }
}

void RadioLowBand::restart(int8_t level) { std::memset(joined_, level, sizeof joined_); }

void RadioLowBand::process(const int8_t *samples, int16_t *out) {
    std::memcpy(joined_ + Overlap, samples, Overlap);
    for (unsigned n = 0; n < Output; ++n) {
        const int8_t *from = n < Overlap / Decimation ? joined_ + n * Decimation : samples + n * Decimation - Overlap;
        int32_t sum = 1 << 9;
#pragma GCC unroll 16
        for (unsigned k = 0; k < Taps; k += 4) {
            const uint32_t four = word(from + k);
            sum = dual(evenBytes(four), word(taps_ + k), sum);
            sum = dual(oddBytes(four), word(taps_ + k + 2), sum);
        }
        out[n] = int16_t(std::clamp<int32_t>(sum >> 10, -32768, 32767));
    }
    std::memcpy(joined_, samples + RadioReceiver::Block - Overlap, Overlap);
}
}

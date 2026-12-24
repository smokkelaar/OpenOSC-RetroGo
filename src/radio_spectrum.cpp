#include "retrogo/radio_spectrum.hpp"
#include <algorithm>
#include <cmath>

namespace retrogo {
namespace {
constexpr float Pi = 3.14159265358979f;
constexpr RadioService Services[] = {
    {60000, "MSF TIME SIGNAL"}, {66666.7f, "RBU TIME SIGNAL"}, {77500, "DCF77 TIME SIGNAL"},
    {129100, "DCF49 GRID CONTROL"}, {135600, "HGA22 GRID CONTROL"}, {139000, "DCF39 GRID CONTROL"},
    {162000, "ALS162 TIME SIGNAL"}};
float decibels(float power) { return 10 * std::log10(power + 1e-12f); }
}

const RadioService *radioService(float hz, float within) {
    for (const auto &service : Services)
        if (std::fabs(service.hz - hz) < within) return &service;
    return nullptr;
}

const RadioService *nextRadioService(float hz, bool up, float margin) {
    const RadioService *best = nullptr;
    for (const auto &service : Services) {
        const float distance = up ? service.hz - hz : hz - service.hz;
        if (distance > margin && (!best || distance < std::fabs(best->hz - hz))) best = &service;
    }
    return best;
}

void RadioSpectrum::initialize(Memory &memory) {
    memory_ = &memory;
    for (unsigned i = 0; i <= Samples / 4; ++i) memory.cosine[i] = std::cos(2 * Pi * float(i) / Samples);
    clear();
}

// cos(2 pi index / Samples) from the stored quadrant.
inline float RadioSpectrum::cosine(unsigned index) const {
    index &= Samples - 1;
    if (index > Samples / 2) index = Samples - index;
    return index <= Samples / 4 ? memory_->cosine[index] : -memory_->cosine[Samples / 2 - index];
}

template <class T> void RadioSpectrum::load(const T *samples, float gain) {
    // The input rests away from code 0 on purpose. Remove that offset first.
    int64_t sum = 0;
    for (unsigned i = 0; i < Samples; ++i) sum += samples[i];
    const float mean = float(sum) / Samples;
    float *out = memory_->transform;
    // A Hann window, normalised so that a sine of one code peak reads 0 dB.
    const float unit = gain * 2 / Samples;
    for (unsigned i = 0; i < Samples; ++i)
        out[i] = (float(samples[i]) - mean) * unit * (1 - cosine(i));
}

void RadioSpectrum::add(const int8_t *samples, float sampleRate) {
    load(samples, 1);
    finish(sampleRate);
}

void RadioSpectrum::add(const int16_t *samples, float scale, float sampleRate) {
    load(samples, 1 / scale);
    finish(sampleRate);
}

void RadioSpectrum::finish(float sampleRate) {
    constexpr unsigned N = Samples / 2;
    float *x = memory_->transform;
    if (binHz_ != sampleRate / Samples) {
        binHz_ = sampleRate / Samples;
        records_ = 0;
    }
    // Complex transform of N points holding even samples in the real part and
    // odd ones in the imaginary part.
    for (unsigned i = 0, j = 0; i < N; ++i) {
        if (i < j) {
            std::swap(x[2 * i], x[2 * j]);
            std::swap(x[2 * i + 1], x[2 * j + 1]);
        }
        unsigned bit = N >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j |= bit;
    }
    for (unsigned half = 1; half < N; half *= 2) {
        const unsigned stride = Samples / (2 * half);
        for (unsigned k = 0; k < half; ++k) {
            const float wr = cosine(k * stride), wi = -cosine(k * stride + 3 * Samples / 4);
            for (unsigned at = k; at < N; at += 2 * half) {
                float *a = x + 2 * at, *b = a + 2 * half;
                const float r = b[0] * wr - b[1] * wi, i = b[0] * wi + b[1] * wr;
                b[0] = a[0] - r;
                b[1] = a[1] - i;
                a[0] += r;
                a[1] += i;
            }
        }
    }
    const float weight = records_ < 8 ? 1.f / float(records_ + 1) : 0.125f;
    float *power = memory_->power;
    for (unsigned k = 0; k < N; ++k) {
        const unsigned m = (N - k) & (N - 1);
        const float ar = x[2 * k] + x[2 * m], ai = x[2 * k + 1] - x[2 * m + 1];
        const float br = x[2 * k + 1] + x[2 * m + 1], bi = x[2 * m] - x[2 * k];
        const float wr = cosine(k), wi = -cosine(k + 3 * Samples / 4);
        const float r = 0.5f * (ar + br * wr - bi * wi), i = 0.5f * (ai + br * wi + bi * wr);
        power[k] += (r * r + i * i - power[k]) * weight;
    }
    if (records_ < 1000) ++records_;
    detect();
}

void RadioSpectrum::detect() {
    const float *power = memory_->power;
    constexpr unsigned Chunk = 64, Chunks = Bins / Chunk;
    for (unsigned c = 0; c < Chunks; ++c) {
        std::copy_n(power + c * Chunk, Chunk, memory_->scratch);
        std::nth_element(memory_->scratch, memory_->scratch + Chunk / 3, memory_->scratch + Chunk);
        memory_->floors[c] = memory_->scratch[Chunk / 3];
    }
    count_ = 0;
    if (!ready()) return;
    // Programme sidebands stay within 4.5 kHz: one carrier per such interval.
    const bool fine = binHz_ < 100;
    const unsigned reach = unsigned((fine ? 400 : 4200) / binHz_) + 1;
    const unsigned first = std::max(unsigned(10000 / binHz_), reach + 1);
    const unsigned last = std::min(unsigned((fine ? 165000 : 1800000) / binHz_), Bins - reach - 2);
    for (unsigned k = first; k < last; ++k) {
        if (power[k] < power[k - 1] || power[k] <= power[k + 1]) continue;
        const float strength = decibels(power[k]) - floorAt(float(k) * binHz_);
        if (strength < 10) continue;
        bool strongest = true;
        for (unsigned d = 2; d <= reach && strongest; ++d)
            strongest = power[k - d] < power[k] && power[k + d] <= power[k];
        if (!strongest) continue;
        const float a = decibels(power[k - 1]), b = decibels(power[k]), c = decibels(power[k + 1]);
        const float curve = a - 2 * b + c;
        const float shift = curve < 0 ? std::clamp(0.5f * (a - c) / curve, -0.5f, 0.5f) : 0;
        // In a noisy place keep the strongest, not those lowest in frequency.
        RadioSignal *slot = signals_ + count_;
        if (count_ < MaxSignals) ++count_;
        else {
            slot = std::min_element(signals_, signals_ + MaxSignals, [](const RadioSignal &x, const RadioSignal &y) {
                return x.strength < y.strength;
            });
            if (slot->strength >= strength) continue;
        }
        RadioSignal &found = *slot;
        found.hz = (float(k) + shift) * binHz_;
        found.strength = strength;
        const float raster = std::round(found.hz / 9000) * 9000;
        const bool broadcast = found.hz > 148000 && found.hz < 284000;
        const bool medium = found.hz > 526000 && found.hz < 1607000;
        found.raster = radioService(found.hz) || ((broadcast || medium) && std::fabs(found.hz - raster) < 120);
    }
}

float RadioSpectrum::floorAt(float hz) const {
    const unsigned chunk = std::min(unsigned(hz / binHz_) / 64, Bins / 64 - 1);
    float lowest = memory_->floors[chunk];
    if (chunk > 1) lowest = std::min(lowest, memory_->floors[chunk - 1]);
    if (chunk + 1 < Bins / 64) lowest = std::min(lowest, memory_->floors[chunk + 1]);
    return decibels(lowest);
}

float RadioSpectrum::level(float fromHz, float toHz) const {
    const unsigned from = std::min(unsigned(std::max(fromHz, 0.f) / binHz_), Bins - 1);
    const unsigned to = std::clamp(unsigned(std::max(toHz, 0.f) / binHz_), from + 1, Bins);
    return decibels(*std::max_element(memory_->power + from, memory_->power + to));
}

const RadioSignal *RadioSpectrum::nearest(float hz, float width) const {
    const RadioSignal *best = nullptr;
    for (unsigned i = 0; i < count_; ++i)
        if (std::fabs(signals_[i].hz - hz) <= width && (!best || signals_[i].strength > best->strength))
            best = &signals_[i];
    return best;
}

const RadioSignal *RadioSpectrum::next(float hz, bool up, float low, float high) const {
    // Skip off-raster carriers inside the broadcast bands: usually interference.
    const float margin = binHz_ < 100 ? 200.f : 2000.f;
    const RadioSignal *best = nullptr;
    for (unsigned i = 0; i < count_; ++i) {
        const auto &signal = signals_[i];
        const bool open = signal.hz < 148000 || signal.hz > 1607000;
        if ((!signal.raster && !open) || signal.hz < low || signal.hz > high) continue;
        const float distance = up ? signal.hz - hz : hz - signal.hz;
        if (distance > margin && (!best || distance < std::fabs(best->hz - hz))) best = &signal;
    }
    return best;
}
}

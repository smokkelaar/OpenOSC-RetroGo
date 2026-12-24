#include "retrogo/radio_tuner.hpp"
#include <algorithm>
#include <cmath>

namespace retrogo {
namespace {
constexpr float Lowest = 10000, RasterFrom = 148500;
constexpr uint32_t SettleMs = 350, RetryMs = 1000, RepeatDelayMs = 350, RepeatMs = 60, LostMs = 4000;
}

void RadioTuner::begin(double hz, unsigned band, uint32_t now) {
    band_ = band < RadioBandCount ? band : 0;
    hz_ = std::clamp(hz, double(std::max(this->band().low, Lowest)), double(this->band().high));
    changed(now);
}

void RadioTuner::scroll(int direction, unsigned steps) {
    for (; steps; --steps) {
        const bool raster = direction > 0 ? hz_ >= RasterFrom : hz_ > RasterFrom + 4500;
        const double step = raster ? 9000 : 1000;
        // To the next raster point, also from an odd frequency in between.
        const double position = hz_ / step;
        const double at = std::round(position);
        const double base = std::fabs(position - at) * step < 200 ? at : direction > 0 ? std::floor(position) : std::ceil(position);
        const auto *service = nextRadioService(float(hz_), direction > 0, 50);
        const double next = (base + direction) * step;
        const bool between = service && (direction > 0 ? service->hz < next - 200 : service->hz > next + 200);
        hz_ = between ? double(service->hz) : next;
    }
    hz_ = std::clamp(hz_, double(std::max(band().low, Lowest)), double(band().high));
}

bool RadioTuner::atService() const { return radioService(float(hz_), 1); }

// A stable instrument clock is within 50 ppm. Do not let interference or
// noise pull the receiver further away from a known frequency.
float RadioTuner::correctionLimit() const { return atService() ? std::max(4.f, float(hz_) * 50e-6f) : 400.f; }

void RadioTuner::take(float hz, const RadioSpectrum &spectrum) {
    const auto *service = radioService(hz, spectrum.binHz() < 100 ? 40.f : 150.f);
    hz_ = service ? service->hz : hz;
    state_ = State::Tuned;
}

float RadioTuner::reach(const RadioSpectrum &spectrum) const {
    return hz_ >= RasterFrom ? 4500.f : spectrum.binHz() < 100 ? 550.f : 1000.f;
}

bool RadioTuner::poll(uint32_t pressed, uint32_t held, uint32_t now, const RadioSpectrum &spectrum) {
    if (pressed & Band) {
        band_ = (band_ + 1) % RadioBandCount;
        const double old = hz_;
        hz_ = std::clamp(hz_, double(std::max(band().low, Lowest)), double(band().high));
        // The current station keeps playing if the new band shows it too.
        if (hz_ == old) return false;
        changed(now);
        return true;
    }
    if (pressed & (Up | Down)) {
        const bool up = pressed & Up;
        const auto *signal = spectrum.next(float(hz_), up, std::max(band().low, Lowest), band().high);
        const auto *service = nextRadioService(float(hz_), up, 200);
        if (service && (service->hz < band().low || service->hz > band().high)) service = nullptr;
        if (!signal && !service) return false;
        if (!signal || (service && std::fabs(service->hz - hz_) < std::fabs(signal->hz - hz_))) take(service->hz, spectrum);
        else take(signal->hz, spectrum);
        return true;
    }
    const bool left = held & Left, right = held & Right;
    if (left != right) {
        const int direction = right ? 1 : -1;
        if (pressed & (Left | Right)) {
            heldSince_ = repeatedAt_ = now;
            // Far enough not to fall back to the station that is left.
            const double from = hz_;
            const auto fallsBack = [&] {
                const auto *signal = spectrum.nearest(float(hz_), reach(spectrum) + 50);
                return signal && std::fabs(signal->hz - from) < 150;
            };
            double last;
            do {
                last = hz_;
                scroll(direction, 1);
            } while (hz_ != last && fallsBack());
            changed(now);
            return true;
        }
        if (now - heldSince_ >= RepeatDelayMs && now - repeatedAt_ >= RepeatMs) {
            repeatedAt_ = now;
            scroll(direction, now - heldSince_ > 3000 && !fine() ? 3 : 1);
            changed(now);
            return true;
        }
        movedAt_ = now;
        return false;
    }
    const bool settled = state_ == State::Scrolling && now - movedAt_ >= SettleMs;
    const bool retry = state_ == State::Empty && now - retryAt_ >= RetryMs;
    if (settled && atService()) {
        state_ = State::Tuned;
        return true;
    }
    if ((!settled && !retry) || !spectrum.ready()) return false;
    retryAt_ = now;
    if (const auto *signal = spectrum.nearest(float(hz_), reach(spectrum))) {
        take(signal->hz, spectrum);
        return true;
    }
    state_ = State::Empty;
    return false;
}

bool RadioTuner::recover(bool locked, uint32_t now, const RadioSpectrum &spectrum) {
    if (state_ != State::Tuned || locked || atService()) {
        lockedAt_ = now;
        return false;
    }
    if (now - lockedAt_ < LostMs || !spectrum.ready()) return false;
    lockedAt_ = now;
    const auto *signal = spectrum.nearest(float(hz_), 1000);
    if (!signal) {
        state_ = State::Empty;
        retryAt_ = now;
        return true;
    }
    // Weak but still there: do not interrupt the sound.
    if (std::fabs(signal->hz - hz_) < 60) return false;
    hz_ = signal->hz;
    return true;
}
}

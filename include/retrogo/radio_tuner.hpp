#pragma once
#include "retrogo/radio_spectrum.hpp"

namespace retrogo {
struct RadioBand { const char *name; float low, high; };
inline constexpr RadioBand RadioBands[] = {
    {"ALL", 0, 1800000}, {"VLF/LF", 0, 160000}, {"LONG WAVE", 140000, 300000}, {"MEDIUM WAVE", 520000, 1720000}};
inline constexpr unsigned RadioBandCount = sizeof(RadioBands) / sizeof(RadioBands[0]);

// Turns keys into a frequency. Scrolling moves over the 9 kHz raster (1 kHz
// below 150 kHz); shortly after the last key the strongest carrier near the
// cursor is taken over to a few hertz and the receiver's AFC does the rest.
// The known time and data signals are fixed stops, also when the spectrum
// does not show them: their frequency is exact, so listening there is enough.
class RadioTuner {
public:
    enum Key : uint32_t { Left = 1, Right = 2, Up = 4, Down = 8, Band = 16 };
    enum class State : uint8_t { Scrolling, Tuned, Empty };
    void begin(double hz, unsigned band, uint32_t now);
    // True when the receiver must be retuned to frequency() and tracking().
    bool poll(uint32_t pressed, uint32_t held, uint32_t now, const RadioSpectrum &spectrum);
    // Follow a station that moved or faded away. Same result as poll().
    bool recover(bool locked, uint32_t now, const RadioSpectrum &spectrum);
    double frequency() const { return hz_; }
    bool tracking() const { return state_ == State::Tuned; }
    State state() const { return state_; }
    float correctionLimit() const;
    unsigned bandIndex() const { return band_; }
    const RadioBand &band() const { return RadioBands[band_]; }
    bool fine() const { return RadioBands[band_].high <= 160000; }

private:
    void scroll(int direction, unsigned steps);
    bool atService() const;
    void take(float hz, const RadioSpectrum &spectrum);
    float reach(const RadioSpectrum &spectrum) const; // How far a carrier may be from the cursor.
    void changed(uint32_t now) { state_ = State::Scrolling; movedAt_ = now; }
    double hz_ = 1008000;
    unsigned band_ = 3;
    uint32_t movedAt_ = 0, heldSince_ = 0, repeatedAt_ = 0, retryAt_ = 0, lockedAt_ = 0;
    State state_ = State::Scrolling;
};
}

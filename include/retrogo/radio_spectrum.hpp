#pragma once
#include <cstdint>

namespace retrogo {
struct RadioSignal {
    float hz = 0;
    float strength = 0; // dB above the local noise floor.
    bool raster = false; // On the 9 kHz broadcast raster, or a known time or data signal.
};
struct RadioService { float hz; const char *name; };
// Continuous carriers in the low frequencies that have no programme audio.
const RadioService *radioService(float hz, float within = 150);
// The first one more than `margin` above or below hz.
const RadioService *nextRadioService(float hz, bool up, float margin);

// Averaged power spectrum of one 16384-sample record, with carrier detection.
class RadioSpectrum {
public:
    static constexpr unsigned Samples = 16384, Bins = Samples / 2, MaxSignals = 48;
    struct Memory { // 128 KiB of CPU workspace.
        float transform[Samples];     // 64 KiB
        float cosine[Samples / 4 + 1]; // First quadrant.
        float power[Bins];            // 32 KiB
        float floors[Bins / 64];
        float scratch[64];
    };
    void initialize(Memory &memory);
    void clear() { records_ = 0; count_ = 0; }
    // Adds a record of int8_t or int16_t samples. `scale` is units per ADC code.
    void add(const int8_t *samples, float sampleRate);
    void add(const int16_t *samples, float scale, float sampleRate);

    bool ready() const { return records_ >= 3; }
    float binHz() const { return binHz_; }
    // Strongest level between two frequencies, in dB relative to one ADC code.
    float level(float fromHz, float toHz) const;
    float floorAt(float hz) const;
    unsigned signals() const { return count_; }
    const RadioSignal &signal(unsigned index) const { return signals_[index]; }
    // Strongest carrier within +-width of hz. Null if only noise is there.
    const RadioSignal *nearest(float hz, float width) const;
    const RadioSignal *next(float hz, bool up, float low, float high) const;

private:
    template <class T> void load(const T *samples, float gain);
    float cosine(unsigned index) const;
    void finish(float sampleRate);
    void detect();
    Memory *memory_ = nullptr;
    RadioSignal signals_[MaxSignals];
    unsigned count_ = 0, records_ = 0;
    float binHz_ = 0;
};
}

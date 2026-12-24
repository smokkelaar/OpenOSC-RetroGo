#pragma once
#include <cstdint>

namespace retrogo {
enum class RadioMode : uint8_t { Am, AmNarrow, Tone };

// Software AM receiver for a continuous stream of signed 8-bit samples of the
// scope input. No peripheral access: the capture interrupt feeds it, and the
// host tests run the same code.
//
//   4 MS/s -> tuned band-pass, decimate by 32 -> 125 kS/s complex
//          -> channel low-pass, decimate by 8 -> 15625 S/s complex
//          -> carrier tracking, envelope (or beat tone), AGC
//          -> 16384 S/s mono PCM for the generator and USB audio
class RadioReceiver {
public:
    static constexpr uint32_t SampleRate = 4000000;
    static constexpr unsigned Block = 16384;    // Samples per process() call.
    static constexpr unsigned MaxAudio = 72;    // PCM samples from one block.
    static constexpr float MinimumHz = 10000, MaximumHz = 1800000;

    // The slow part of tuning, computed outside the interrupt.
    struct Channel {
        static constexpr unsigned Taps = 96;    // Three cascaded 32-sample averages, shifted to the carrier.
        alignas(4) int16_t taps[Taps * 2]{};    // Per four samples: I(0,2) Q(0,2) I(1,3) Q(1,3).
        double hz = 0;
        bool track = false;                     // Follow the carrier (AFC),
        float limit = 400;                      // at most this many hertz away.
    };
    static void prepare(double hz, bool track, Channel &out, float limit = 400);

    void reset();
    // The caller excludes process() during these two calls.
    void tune(const Channel &channel);
    void mode(RadioMode mode);
    RadioMode mode() const { return mode_; }

    // Consumes Block samples. Returns the number of PCM samples written.
    unsigned process(const int8_t *samples, int16_t *pcm);

    double frequency() const { return channel_.hz + offset_; } // Including the carrier correction.
    float correction() const { return offset_; }
    bool locked() const { return locked_; }
    float carrier() const { return level_; }    // Carrier amplitude in ADC codes.
    // Complex average of the last block: the carrier within about 120 Hz.
    float blockI() const { return meanI_; }
    float blockQ() const { return meanQ_; }

private:
    static constexpr unsigned Decimation = 32, IfBlock = Block / Decimation;
    static constexpr unsigned AudioDecimation = 8, AudioBlock = IfBlock / AudioDecimation;
    static constexpr unsigned FilterTaps = 128;
    static constexpr unsigned Overlap = Channel::Taps - Decimation;
    static constexpr float IfRate = float(SampleRate) / Decimation;
    static constexpr float AudioRate = IfRate / AudioDecimation;

    void rotate(const int32_t (&raw)[2], unsigned index);
    void retuneOscillator();
    void track(float i, float q, float power);

    Channel channel_;
    RadioMode mode_ = RadioMode::Am;
    alignas(4) int8_t joined_[Overlap * 2]{};   // Tail of the last block, then the head of this one.
    float inI_[FilterTaps + IfBlock]{}, inQ_[FilterTaps + IfBlock]{};
    float filter_[2][FilterTaps]{};             // Wide and narrow low-pass.
    float cos_ = 1, sin_ = 0, stepCos_ = 1, stepSin_ = 0;
    float beatCos_ = 1, beatSin_ = 0, beatStepCos_ = 1, beatStepSin_ = 0;
    float offset_ = 0, error_ = 0, meanI_ = 0, meanQ_ = 0, carrierPower_ = 0, totalPower_ = 0;
    float level_ = 0, gain_ = 0;
    float recent_[4]{};                         // Resampler history.
    uint32_t phase_ = 0;
    unsigned settled_ = 0;                      // Blocks since tuning, saturating.
    bool locked_ = false;
};

// Low-pass and decimate by 8 to 500 kS/s for the fine view below 160 kHz.
class RadioLowBand {
public:
    static constexpr unsigned Decimation = 8, Output = RadioReceiver::Block / Decimation;
    static constexpr float Scale = 64;          // Output units per ADC code.
    void initialize();
    // Continue from a constant input, after a pause between blocks.
    void restart(int8_t level);
    void process(const int8_t *samples, int16_t *out);
private:
    static constexpr unsigned Taps = 64, Overlap = Taps - Decimation;
    alignas(4) int16_t taps_[Taps]{};
    alignas(4) int8_t joined_[Overlap * 2]{};
};
}

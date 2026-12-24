#pragma once
#include "retrogo/controls.hpp"
#include "retrogo/game_volume.hpp"
#include "retrogo/radio_dcf77.hpp"
#include "retrogo/radio_input.hpp"
#include "retrogo/radio_spectrum.hpp"
#include "retrogo/radio_tuner.hpp"
#include "retrogo/video.hpp"

namespace retrogo {
// The radio page: scope input CH1 to the generator jack and USB audio.
class Radio {
public:
    struct Settings { // Saved as one record.
        uint32_t hz = 1008000;
        uint8_t band = 0, mode = 0, volume = 100, reserved = 0;
    };
    static constexpr unsigned SampleMemory = RadioInput::RingBytes + RadioSpectrum::Samples * 2;

    // `samples` is DMA-reachable, `workspace` ordinary CPU memory. Both stay
    // in use until stop().
    bool start(void *samples, RadioSpectrum::Memory &workspace, const Settings &settings);
    Settings stop();
    bool running() const { return running_; }
    void keys(uint32_t pressed, uint32_t held, uint32_t now);
    // Process a captured record. True when the screen should be drawn.
    bool poll(uint32_t now);
    void draw(Canvas &canvas, const char *battery, const char *notice);
    // Whether the generator jack plays. Off before the output is stopped.
    void sound(bool enabled);
    // The decoder, while tuned to DCF77.
    const Dcf77::Status *timeSignal() const { return timeSignal_ ? &clock_.status() : nullptr; }

private:
    static void block(const int8_t *samples);
    void capture(const int8_t *samples);
    void tune();
    void restartSpectrum();
    void adjustRange(uint32_t now);
    static Radio *active_;

    RadioReceiver receiver_;
    RadioLowBand lowBand_;
    RadioSpectrum spectrum_;
    RadioTuner tuner_;
    Dcf77 clock_;
    RadioReceiver::Channel channel_;
    GameVolume volume_;
    int8_t *ring_ = nullptr;
    void *record_ = nullptr; // Shared with the interrupt through recordState_.
    enum class Record : uint8_t { Empty, Filling, Full };
    volatile Record recordState_ = Record::Empty;
    volatile bool fine_ = false, sound_ = false, timeSignal_ = false;
    unsigned filled_ = 0;
    unsigned range_ = 0;
    uint32_t settledAt_ = 0, quietSince_ = 0, drawnAt_ = 0, recordAt_ = 0;
    bool overload_ = false, running_ = false;
};
}

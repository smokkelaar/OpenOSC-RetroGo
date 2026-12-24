#include "retrogo/radio.hpp"
#include "retrogo/audio_output.hpp"
#include "retrogo/radio_view.hpp"
#include "retrogo/usb_audio.hpp"
#include "retrogo/usb_pcm.hpp"
#include "openosc/platform/critical_section.hpp"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace retrogo {
namespace {
constexpr unsigned HighestRange = 7;       // 2 V/div.
constexpr uint32_t RangeSettleMs = 120, RangeDownMs = 3000;
constexpr uint32_t RecordMs = 60, DrawMs = 80;
constexpr double Dcf77Hz = 77500, Dcf77Reach = 100;
}
Radio *Radio::active_ = nullptr;

bool Radio::start(void *samples, RadioSpectrum::Memory &workspace, const Settings &settings) {
    ring_ = static_cast<int8_t *>(samples);
    record_ = ring_ + RadioInput::RingBytes;
    receiver_.reset();
    receiver_.mode(settings.mode <= unsigned(RadioMode::Tone) ? RadioMode(settings.mode) : RadioMode::Am);
    lowBand_.initialize();
    spectrum_.initialize(workspace);
    volume_ = GameVolume();
    for (unsigned level = std::min<unsigned>(settings.volume, 100); volume_.percent() > level;) volume_.press(GameVolume::Down);
    tuner_.begin(settings.hz, settings.band, 0);
    fine_ = tuner_.fine();
    range_ = 0;
    settledAt_ = quietSince_ = drawnAt_ = recordAt_ = 0;
    overload_ = false;
    sound_ = timeSignal_ = false;
    filled_ = 0;
    recordState_ = Record::Empty;
    tune();
    usbPcmReset();
    audioQuiet();
    active_ = this;
    running_ = RadioInput::start(ring_, range_, block);
    if (!running_) {
        RadioInput::stop();
        active_ = nullptr;
    }
    return running_;
}

Radio::Settings Radio::stop() {
    Settings result;
    result.hz = uint32_t(tuner_.frequency() + 0.5);
    result.band = uint8_t(tuner_.bandIndex());
    result.mode = uint8_t(receiver_.mode());
    result.volume = uint8_t(volume_.percent());
    RadioInput::stop();
    active_ = nullptr;
    running_ = sound_ = false;
    audioQuiet();
    usbPcmReset();
    return result;
}

void Radio::sound(bool enabled) { sound_ = enabled; }

void Radio::block(const int8_t *samples) {
    if (active_) active_->capture(samples);
}

// Interrupt context, every 4.096 ms.
void Radio::capture(const int8_t *samples) {
    int16_t pcm[RadioReceiver::MaxAudio];
    const unsigned count = receiver_.process(samples, pcm);
    if (timeSignal_) clock_.add(receiver_.blockI(), receiver_.blockQ());
    volume_.apply(pcm, count);
    if (sound_) audioSubmit(pcm, count);
    if (usbAudioStreaming()) usbPcmSubmit(pcm, count);
    if (recordState_ != Record::Filling) return;
    if (!fine_) {
        std::memcpy(record_, samples, RadioReceiver::Block);
        recordState_ = Record::Full;
        return;
    }
    if (!filled_) lowBand_.restart(samples[0]);
    lowBand_.process(samples, static_cast<int16_t *>(record_) + filled_);
    filled_ += RadioLowBand::Output;
    if (filled_ == RadioSpectrum::Samples) recordState_ = Record::Full;
}

void Radio::tune() {
    RadioReceiver::prepare(tuner_.frequency(), tuner_.tracking(), channel_, tuner_.correctionLimit());
    const bool timeSignal = tuner_.tracking() && std::fabs(tuner_.frequency() - Dcf77Hz) < Dcf77Reach;
    const openosc::CriticalSection lock;
    receiver_.tune(channel_);
    // Retuning to the same signal must not lose the count of the seconds.
    if (timeSignal && !timeSignal_) clock_.reset();
    timeSignal_ = timeSignal;
}

void Radio::restartSpectrum() {
    {
        const openosc::CriticalSection lock;
        fine_ = tuner_.fine();
        filled_ = 0;
        recordState_ = Record::Empty;
    }
    spectrum_.clear();
}

void Radio::keys(uint32_t pressed, uint32_t held, uint32_t now) {
    volume_.press(pressed & GameVolume::Keys);
    if (pressed & (1u << RG_F4_KEY)) {
        const auto next = RadioMode((unsigned(receiver_.mode()) + 1) % 3);
        const openosc::CriticalSection lock;
        receiver_.mode(next);
    }
    const auto map = [](uint32_t keys) {
        uint32_t result = 0;
        if (keys & (1u << RG_LEFT_KEY)) result |= RadioTuner::Left;
        if (keys & (1u << RG_RIGHT_KEY)) result |= RadioTuner::Right;
        if (keys & (1u << RG_UP_KEY)) result |= RadioTuner::Up;
        if (keys & (1u << RG_DOWN_KEY)) result |= RadioTuner::Down;
        if (keys & (1u << RG_F1_KEY)) result |= RadioTuner::Band;
        return result;
    };
    const unsigned band = tuner_.bandIndex();
    if (tuner_.poll(map(pressed), map(held), now, spectrum_) ||
        tuner_.recover(receiver_.locked(), now, spectrum_)) tune();
    if (tuner_.bandIndex() != band && tuner_.fine() != fine_) restartSpectrum();
}

// Keep the signal inside the ADC and, as long as possible, on one side of
// code 0: reads during the 0xFF/0x00 transition are unreliable.
void Radio::adjustRange(uint32_t now) {
    const auto *samples = ring_;
    if (!settledAt_) settledAt_ = now + RangeSettleMs;
    if (int32_t(now - settledAt_) < 0) return;
    // The ring is live. A few samples from two different moments do no harm
    // here, and unlike the record it is also raw in the fine band.
    int32_t sum = 0;
    unsigned rails = 0;
    constexpr unsigned Count = RadioInput::RingBytes / 8;
    for (unsigned i = 0; i < Count; ++i) {
        sum += samples[i * 8];
        rails += samples[i * 8] >= 125 || samples[i * 8] <= -127;
    }
    const int mean = sum / int(Count);
    const bool centred = std::abs(mean - RadioInput::RestCode) < 25;
    const int limit = centred ? mean - 3 : 100;
    unsigned large = 0, medium = 0;
    for (unsigned i = 0; i < Count; ++i) {
        const int swing = std::abs(samples[i * 8] - mean);
        large += swing > limit;
        medium += swing > 12; // Fits after the largest step down, a factor 2.5.
    }
    unsigned next = range_;
    const bool tooLarge = large > 4 || rails > 4;
    overload_ = tooLarge && range_ == HighestRange;
    if (medium > 4) quietSince_ = now;
    if (tooLarge && range_ < HighestRange) next = range_ + 1;
    else if (range_ && now - quietSince_ > RangeDownMs) next = range_ - 1;
    if (next == range_ || !RadioInput::range(next)) return;
    range_ = next;
    quietSince_ = now;
    settledAt_ = now + RangeSettleMs;
    restartSpectrum();
    tune(); // Restart the level control on the new scale.
}

bool Radio::poll(uint32_t now) {
    if (!running_) return false;
    if (RadioInput::failed()) {
        RadioInput::stop();
        clock_.reset(); // Time went by unseen.
        running_ = RadioInput::start(ring_, range_, block);
        settledAt_ = now + RangeSettleMs;
        restartSpectrum();
        if (!running_) return true;
    }
    if (recordState_ == Record::Full) {
        if (int32_t(now - settledAt_) >= 0) {
            if (fine_) spectrum_.add(static_cast<const int16_t *>(record_), RadioLowBand::Scale,
                                     float(RadioReceiver::SampleRate) / RadioLowBand::Decimation);
            else spectrum_.add(static_cast<const int8_t *>(record_), float(RadioReceiver::SampleRate));
        }
        recordState_ = Record::Empty;
        adjustRange(now);
    }
    if (recordState_ == Record::Empty && now - recordAt_ >= RecordMs) {
        recordAt_ = now;
        filled_ = 0;
        recordState_ = Record::Filling;
    }
    if (now - drawnAt_ < DrawMs) return false;
    drawnAt_ = now;
    return true;
}

void Radio::draw(Canvas &canvas, const char *battery, const char *notice) {
    RadioStatus status;
    Dcf77::Status clock;
    {
        const openosc::CriticalSection lock;
        status.hz = tuner_.tracking() ? receiver_.frequency() : tuner_.frequency();
        status.correction = receiver_.correction();
        status.carrier = receiver_.carrier();
        status.locked = receiver_.locked();
        clock = clock_.status();
    }
    status.mode = receiver_.mode();
    status.sound = sound_ || usbAudioStreaming();
    status.volume = volume_.percent();
    status.overload = overload_;
    status.millivolts = RadioInput::millivolts(range_);
    status.load = RadioInput::load();
    status.gaps = RadioInput::gaps();
    status.battery = battery;
    status.notice = notice;
    if (timeSignal_) status.clock = &clock;
    drawRadio(canvas, tuner_, spectrum_, status);
}
}

#pragma once
#include <cstdint>

namespace retrogo {
struct Dcf77Time {
    uint8_t minute = 0, hour = 0, day = 0, weekday = 0, month = 0, year = 0; // Monday is 1.
    bool summer = false, change = false, leap = false; // CEST; clock change or leap second announced.
};

// Decodes the DCF77 time signal from the carrier amplitude. The carrier drops
// for 100 ms (0) or 200 ms (1) at the start of every second except the last
// one of a minute. The 59 bits describe the minute that starts after them.
class Dcf77 {
public:
    static constexpr uint32_t StepUs = 4096; // One receiver block.
    enum Bit : uint8_t { Zero, One, Unknown };
    struct Status {
        bool pulses = false;      // The one-second rhythm is found.
        bool minute = false;      // `second` counts from a received minute mark.
        bool valid = false;       // `time` is known.
        bool confirmed = false;   // Two minutes in a row agree.
        bool rejected = false;    // The last complete minute failed its checks.
        unsigned second = 0;      // Being received now.
        Dcf77Time time;           // Current minute.
        uint8_t bits[60]{};       // Of this minute; Unknown until received.
    };
    void reset();
    void add(float amplitude);    // Every StepUs.
    const Status &status() const { return status_; }
    static bool decode(const uint8_t (&bits)[60], Dcf77Time &out);
    static const char *meaning(unsigned second);

private:
    static constexpr unsigned Bins = 125;    // 8 ms each.
    static constexpr uint32_t Second = 1000000, BinUs = Second / Bins;
    void findPhase();
    void endSecond();
    void startMinute();
    Status status_;
    float fold_[Bins]{};          // Averaged amplitude over one second.
    uint32_t clock_ = 0, phase_ = 0, position_ = 0;
    float first_ = 0, second_ = 0, rest_ = 0;
    unsigned firstCount_ = 0, secondCount_ = 0, restCount_ = 0;
    unsigned seconds_ = 0;        // Folded since reset, saturating.
    bool marker_ = false, evaluated_ = false;
};
}

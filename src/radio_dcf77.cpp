#include "retrogo/radio_dcf77.hpp"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace retrogo {
namespace {
unsigned bcd(const uint8_t *bits, unsigned count) {
    constexpr uint8_t Weights[] = {1, 2, 4, 8, 10, 20, 40, 80};
    unsigned value = 0;
    for (unsigned i = 0; i < count; ++i) value += bits[i] * Weights[i];
    return value;
}
bool even(const uint8_t *bits, unsigned count) {
    unsigned sum = 0;
    for (unsigned i = 0; i < count; ++i) sum += bits[i];
    return !(sum & 1);
}
bool decimal(const uint8_t *bits) { return bcd(bits, 4) < 10; }
unsigned daysIn(unsigned month, unsigned year) {
    constexpr uint8_t Days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return Days[month - 1] + (month == 2 && year % 4 == 0);
}
unsigned weekday(unsigned day, unsigned month, unsigned year) { // 2000..2099, Monday is 1.
    unsigned days = 5 + year * 365 + (year + 3) / 4 + day - 1; // 1 January 2000 was a Saturday.
    for (unsigned m = 1; m < month; ++m) days += daysIn(m, year);
    return days % 7 + 1;
}
}

bool Dcf77::decode(const uint8_t (&bits)[60], Dcf77Time &out) {
    for (unsigned i = 0; i < 59; ++i)
        if (bits[i] > One) return false;
    if (bits[0] || !bits[20] || bits[17] == bits[18]) return false;
    if (!even(bits + 21, 8) || !even(bits + 29, 7) || !even(bits + 36, 23)) return false;
    if (!decimal(bits + 21) || !decimal(bits + 29) || !decimal(bits + 36) || !decimal(bits + 45) ||
        !decimal(bits + 50) || bcd(bits + 54, 4) > 9) return false;
    Dcf77Time time;
    time.minute = uint8_t(bcd(bits + 21, 7));
    time.hour = uint8_t(bcd(bits + 29, 6));
    time.day = uint8_t(bcd(bits + 36, 6));
    time.weekday = uint8_t(bcd(bits + 42, 3));
    time.month = uint8_t(bcd(bits + 45, 5));
    time.year = uint8_t(bcd(bits + 50, 8));
    time.change = bits[16];
    time.summer = bits[17];
    time.leap = bits[19];
    if (time.minute > 59 || time.hour > 23 || !time.month || time.month > 12 || !time.day ||
        time.day > daysIn(time.month, time.year) || time.weekday != weekday(time.day, time.month, time.year)) return false;
    out = time;
    return true;
}

const char *Dcf77::meaning(unsigned second) {
    if (second == 0) return "START OF MINUTE";
    if (second < 15) return "ENCRYPTED WEATHER AND WARNINGS";
    if (second == 15) return "TRANSMITTER STATUS";
    if (second == 16) return "CLOCK CHANGE ANNOUNCED";
    if (second < 19) return "SUMMER OR WINTER TIME";
    if (second == 19) return "LEAP SECOND ANNOUNCED";
    if (second == 20) return "START OF TIME";
    if (second < 28) return "MINUTE";
    if (second == 28) return "CHECK OF MINUTE";
    if (second < 35) return "HOUR";
    if (second == 35) return "CHECK OF HOUR";
    if (second < 42) return "DAY";
    if (second < 45) return "DAY OF THE WEEK";
    if (second < 50) return "MONTH";
    if (second < 58) return "YEAR";
    if (second == 58) return "CHECK OF DATE";
    return "MINUTE MARK";
}

void Dcf77::reset() {
    *this = Dcf77();
    std::memset(status_.bits, Unknown, sizeof status_.bits);
}

float Dcf77::Sum::level() const { return count ? std::sqrt(i * i + q * q) / float(count) : 0; }

void Dcf77::add(float i, float q) {
    recentI_[recent_] = i;
    recentQ_[recent_] = q;
    recent_ = (recent_ + 1) % Smooth;
    float sumI = 0, sumQ = 0;
    for (unsigned n = 0; n < Smooth; ++n) { sumI += recentI_[n]; sumQ += recentQ_[n]; }
    float &bin = fold_[clock_ / BinUs];
    bin += (std::sqrt(sumI * sumI + sumQ * sumQ) / Smooth - bin) * std::max(1.f / float(seconds_ + 1), 0.06f);
    const uint32_t previous = position_;
    clock_ += StepUs;
    if (clock_ >= Second) {
        clock_ -= Second;
        if (seconds_ < 1000) ++seconds_;
        if (seconds_ >= 8 && !status_.pulses) findPhase();
    }
    position_ = (clock_ + Second - phase_) % Second;
    if (!status_.pulses) return;
    if (position_ < previous) {
        evaluated_ = false;
        if (marker_) startMinute();
        else if (status_.minute && ++status_.second > 59) {
            // The mark did not come: the count was wrong or the signal is gone.
            status_.minute = status_.valid = status_.confirmed = false;
            status_.second = 0;
        }
        marker_ = false;
    }
    // Leave out the edges of the pulses.
    constexpr uint32_t Length = 80000, RestFrom = 240000;
    unsigned part = Parts;
    if (position_ > 12000 && position_ < 12000 + Length) part = 0;
    else if (position_ > 112000 && position_ < 112000 + Length) part = 1;
    else if (position_ >= RestFrom && position_ < RestFrom + Rest * Length) part = 2 + (position_ - RestFrom) / Length;
    if (part < Parts) {
        parts_[part].i += i;
        parts_[part].q += q;
        ++parts_[part].count;
    } else if (position_ >= 900000 && !evaluated_) {
        evaluated_ = true;
        endSecond();
        findPhase(); // Follows the clock difference, far from any pulse.
    }
}

// The start of the second is where the averaged amplitude falls the most.
void Dcf77::findPhase() {
    constexpr unsigned Width = 12; // 96 ms.
    float total = 0, best = 0;
    for (float v : fold_) total += v;
    unsigned at = 0;
    for (unsigned p = 0; p < Bins; ++p) {
        float drop = 0;
        for (unsigned i = 0; i < Width; ++i) drop += fold_[(p + Bins - 1 - i) % Bins] - fold_[(p + i) % Bins];
        if (drop > best) { best = drop; at = p; }
    }
    const float mean = total / Bins;
    const bool found = best / Width > (status_.pulses ? 0.2f : 0.3f) * mean && mean > 0;
    if (!found) {
        if (status_.pulses) reset();
        return;
    }
    // The moving average is late by half its length.
    const uint32_t start = (at * BinUs + Second - (Smooth - 1) * StepUs / 2) % Second;
    if (!status_.pulses) {
        phase_ = start;
        status_.pulses = true;
        evaluated_ = true; // Skip the rest of this second.
        std::fill(parts_, parts_ + Parts, Sum());
        return;
    }
    const int32_t apart = int32_t((start + Second + Second / 2 - phase_) % Second) - int32_t(Second / 2);
    if (std::abs(apart) > 60000) reset();
    else phase_ = uint32_t(int32_t(phase_ + Second) + apart / 4) % Second;
}

void Dcf77::endSecond() {
    float high = 0;
    for (unsigned n = 2; n < Parts; ++n) high += parts_[n].level() / Rest;
    const bool complete = parts_[0].count && parts_[1].count;
    const bool low1 = parts_[0].level() < 0.6f * high, low2 = parts_[1].level() < 0.6f * high;
    std::fill(parts_, parts_ + Parts, Sum());
    if (!complete) return;
    if (!low1 && !low2) {
        // Noise can hide one pulse. Trust a mark in mid-minute only if the
        // count was not confirmed by a decoded minute.
        if (!status_.minute || status_.second == 59 || !status_.valid) marker_ = true;
        return;
    }
    if (status_.minute) status_.bits[status_.second] = low1 ? (low2 ? One : Zero) : Unknown;
}

void Dcf77::startMinute() {
    const bool complete = status_.minute && status_.second == 59;
    bool known = false;
    if (status_.valid) { // Free-running clock, until the new minute is checked.
        known = true;
        auto &time = status_.time;
        if (++time.minute == 60) {
            time.minute = 0;
            // Only a received minute tells the new date or the changed clock.
            if (++time.hour == 24 || time.change) known = false;
        }
    }
    if (complete) {
        Dcf77Time received;
        if (decode(status_.bits, received)) {
            status_.confirmed = known && received.minute == status_.time.minute &&
                                (received.hour == status_.time.hour || !received.minute);
            status_.time = received;
            known = true;
            status_.rejected = false;
        } else {
            status_.rejected = true;
        }
    }
    status_.valid = known;
    if (!known) status_.confirmed = false;
    status_.minute = true;
    status_.second = 0;
    std::memset(status_.bits, Unknown, sizeof status_.bits);
}
}

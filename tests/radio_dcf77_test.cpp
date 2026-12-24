// Independent DCF77 encoder against the production decoder.
#include "retrogo/radio_dcf77.hpp"
#include "dcf77_encoder.hpp"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <random>

using namespace retrogo;
#define CHECK(condition) do { if (!(condition)) { std::printf("%s:%d: %s\n", __FILE__, __LINE__, #condition); std::exit(1); } } while (0)

namespace {
bool matches(const Dcf77Time &time, time_t when) {
    std::tm t{};
    gmtime_r(&when, &t);
    return time.minute == t.tm_min && time.hour == t.tm_hour && time.day == t.tm_mday && time.month == t.tm_mon + 1 &&
           time.year == t.tm_year - 100 && time.weekday == (t.tm_wday ? t.tm_wday : 7);
}

struct Result { double firstValid = -1; unsigned wrong = 0, valid = 0, total = 0; bool confirmed = false; };

// `noise` is the standard deviation of I and of Q in one 4 ms step, carrier = 1.
Result receive(time_t start, double seconds, double noise, double clockError = 0, double fadeAt = -1, double offset = 2) {
    static Dcf77 decoder;
    decoder.reset();
    std::mt19937 random(7);
    std::normal_distribution<double> normal;
    Result result;
    uint8_t bits[60];
    time_t encoded = 0;
    for (double t = 0; t < seconds; t += 0.004096 * (1 + clockError)) {
        const time_t now = start + time_t(t);
        const unsigned second = unsigned(now % 60);
        if (now / 60 + 1 != encoded) { encoded = now / 60 + 1; encode(encoded * 60, false, bits); }
        const double into = t - std::floor(t);
        double level = second < 59 && into < (bits[second] ? .2 : .1) ? .15 : 1;
        if (fadeAt >= 0 && t > fadeAt && t < fadeAt + 20) level = 0;
        const double angle = 6.283185307179586 * offset * t; // What the tuning leaves over.
        decoder.add(float(0.01 * (level * std::cos(angle) + noise * normal(random))),
                    float(0.01 * (level * std::sin(angle) + noise * normal(random))));
        const auto &status = decoder.status();
        if (into < .05 || into > .95) continue; // Up to a few steps of detection delay.
        ++result.total;
        if (!status.valid) continue;
        ++result.valid;
        if (result.firstValid < 0) result.firstValid = t;
        result.wrong += !matches(status.time, now) || status.second != second;
        result.confirmed |= status.confirmed;
    }
    return result;
}
}

int main() {
    constexpr time_t Christmas = 1798155000; // 24 December 2026, 23:30:00 on a CET clock.
    uint8_t bits[60];
    Dcf77Time time;
    // Every hour of 2024 to 2099, with the date checks that go with it.
    for (time_t t = 1704067200; t < 4102444800; t += 3600 + 60) {
        encode(t, t % 7 == 0, bits);
        CHECK(Dcf77::decode(bits, time) && matches(time, t) && time.summer == (t % 7 == 0));
    }
    // Any single wrong bit in the time or date is refused.
    encode(Christmas, false, bits);
    for (unsigned i = 17; i < 59; ++i) {
        if (i == 19) continue; // Leap second announcement: carries no check.
        bits[i] ^= 1;
        CHECK(!Dcf77::decode(bits, time));
        bits[i] ^= 1;
    }
    for (double noise : {0., .2, .4, .6}) {
        // Start in the middle of a minute; run past midnight with a 50 ppm error.
        const auto r = receive(Christmas + 17, 2400, noise, 50e-6);
        std::printf("noise %.1f: time after %.0f s, known %.1f%%, wrong %u\n", noise, r.firstValid, 100. * r.valid / r.total, r.wrong);
        CHECK(r.wrong == 0 && r.confirmed && r.firstValid > 0 && r.firstValid < 240);
    }
    // A fade of 20 s: never a wrong time, and it comes back.
    const auto faded = receive(Christmas, 600, .1, 0, 200);
    CHECK(faded.wrong == 0 && faded.valid > faded.total / 2);
    // Noise alone is no time.
    Dcf77 idle;
    idle.reset();
    std::mt19937 random(3);
    std::normal_distribution<double> normal;
    for (unsigned n = 0; n < 500000; ++n) {
        idle.add(float(normal(random)), float(normal(random)));
        CHECK(!idle.status().valid);
    }
    std::puts("DCF77 tests passed");
}

#pragma once
#include <cstdint>
#include <cstring>
#include <ctime>

// The frame sent during the minute before `when` (UTC seconds of a CET clock).
inline void encode(time_t when, bool summer, uint8_t (&bits)[60]) {
    std::tm t{};
    gmtime_r(&when, &t);
    std::memset(bits, 0, sizeof bits);
    const auto put = [&bits](unsigned at, unsigned count, unsigned value) {
        unsigned code = value / 10 << 4 | value % 10;
        for (unsigned i = 0; i < count; ++i) bits[at + i] = code >> i & 1;
    };
    const auto parity = [&bits](unsigned from, unsigned to) {
        for (unsigned i = from; i < to; ++i) bits[to] ^= bits[i];
    };
    for (unsigned i = 1; i < 15; ++i) bits[i] = (when / 60 * 7 + i * i) % 3 == 0;
    bits[17] = summer;
    bits[18] = !summer;
    bits[20] = 1;
    put(21, 7, unsigned(t.tm_min));
    parity(21, 28);
    put(29, 6, unsigned(t.tm_hour));
    parity(29, 35);
    put(36, 6, unsigned(t.tm_mday));
    put(42, 3, unsigned(t.tm_wday ? t.tm_wday : 7));
    put(45, 5, unsigned(t.tm_mon + 1));
    put(50, 8, unsigned(t.tm_year - 100));
    parity(36, 58);
}

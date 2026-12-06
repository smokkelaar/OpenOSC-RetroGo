#pragma once
#include <cstdint>

namespace retrogo {
// Accumulate playing time across pauses. A pending save stays due while the
// checkpoint writer is busy. Menu time and the wrapping board tick are harmless.
class AutoStateTimer {
public:
    static constexpr unsigned DefaultMinutes = 5;
    static constexpr bool valid(unsigned minutes) {
        return minutes == 0 || minutes == 1 || minutes == 5 || minutes == 15;
    }
    void resume(uint32_t now) { last_ = now; }
    void reset(uint32_t now) { elapsed_ = 0; resume(now); }
    bool due(uint32_t now, unsigned minutes) {
        const uint32_t step = now - last_;
        last_ = now;
        if (!minutes) return false;
        const uint32_t limit = minutes * 60000u;
        if (elapsed_ >= limit || step >= limit - elapsed_) elapsed_ = limit;
        else elapsed_ += step;
        return elapsed_ >= limit;
    }
private:
    uint32_t last_ = 0, elapsed_ = 0;
};
}

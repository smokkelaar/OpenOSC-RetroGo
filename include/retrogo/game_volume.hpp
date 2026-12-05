#pragma once
#include "retrogo/core.h"
#include <algorithm>

namespace retrogo {
class GameVolume {
public:
    static constexpr uint32_t Down = 1u << RG_AUTO_KEY;
    static constexpr uint32_t Up = 1u << RG_HOLD_KEY;
    static constexpr uint32_t Keys = Down | Up;

    // Call once per debounced press. At the end of the range the badge can
    // still confirm the current level. A simultaneous press cancels out.
    bool press(uint32_t pressedKeys) {
        switch (pressedKeys & Keys) {
        case Down: percent_ = std::max(0, percent_ - 10); return true;
        case Up:   percent_ = std::min(100, percent_ + 10); return true;
        default:   return false;
        }
    }

    unsigned percent() const { return static_cast<unsigned>(percent_); }

    void apply(int16_t *samples, unsigned count) const {
        if (percent_ == 100) return;
        for (unsigned i = 0; i < count; ++i)
            samples[i] = static_cast<int16_t>(int32_t(samples[i]) * percent_ / 100);
    }

private:
    int percent_ = 100;
};
}

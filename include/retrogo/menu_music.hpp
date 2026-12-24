#pragma once
#include <cstdint>

namespace retrogo {
class MenuMusic {
public:
    void render(int16_t *out, unsigned count, unsigned percent);
private:
    struct Voice { uint32_t phase, pitch, age, strength; };
    Voice voices_[10]{};
    unsigned cursor_ = 0, tick_ = 0, remaining_ = 0, gain_ = 0;
    void strike(unsigned midi, unsigned velocity);
    void advance();
};
}

#include "retrogo/controls.hpp"
#include "retrogo/game_volume.hpp"
#include <array>
#include <cassert>
#include <cstdio>

int main() {
    using namespace retrogo;
    GameVolume volume;
    const std::array<int16_t, 7> original{{-32768, -129, -1, 0, 1, 129, 32767}};
    for (int step = 10; step >= 0; --step) {
        assert(volume.percent() == unsigned(step * 10));
        auto output = original;
        volume.apply(output.data(), output.size());
        for (unsigned i = 0; i < original.size(); ++i)
            assert(output[i] == int32_t(original[i]) * step / 10);
        assert(volume.press(GameVolume::Down));
    }
    assert(!volume.press(GameVolume::Keys) && volume.percent() == 0);
    Input input;
    for (unsigned ms = 0; ms < 300; ++ms) {
        input.poll(ms < 20 ? 0 : GameVolume::Up, ms);
        volume.press(input.pressed());
    }
    assert(volume.percent() == 10); // Holding a key produces one debounced edge.
    for (unsigned i = 0; i < 15; ++i) volume.press(GameVolume::Up);
    assert(volume.percent() == 100);
    assert(!volume.press(1u << RG_MODE_KEY));
    Bindings old{};
    old.fill(RG_UNBOUND);
    old[RG_A] = RG_HOLD_KEY;
    old[RG_B] = RG_AUTO_KEY;
    old[RG_START] = RG_F1_KEY;
    auto active = old;
    reserveVolumeKeys(active, 4);
    assert(translate(active, GameVolume::Keys) == 0);
    assert(translate(active, 1u << RG_F1_KEY) == (1u << RG_START));
    reserveVolumeKeys(old, 3);
    assert(translate(old, GameVolume::Keys) == ((1u << RG_A) | (1u << RG_B)));
    std::puts("Volume steps, clipping, mute, physical edges and legacy bindings passed.");
}

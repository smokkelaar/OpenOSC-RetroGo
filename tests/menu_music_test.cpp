#include "retrogo/menu_music.hpp"
#include "retrogo/audio_output.hpp"
#include <cassert>
#include <cstdio>
#include <algorithm>
#include <cstdlib>

int main(int argc, char **argv) {
    using namespace retrogo;
    MenuMusic music;
    assert(audioStart());
    FILE *raw = argc == 2 ? std::fopen(argv[1], "wb") : nullptr;
    if (argc == 2) assert(raw);
    int16_t block[128];
    int peak = 0, firstPeak = 0;
    for (unsigned i = 0; i < 128 * 120; ++i) {
        music.render(block, 128, i < 128 * 60 ? 40 : 100);
        if (raw && i < 128 * 60) assert(std::fwrite(block, sizeof(block), 1, raw) == 1);
        for (auto v : block) peak = std::max(peak, std::abs(int(v)));
        if (i + 1 == 128 * 60) firstPeak = peak;
        assert(audioSubmit(block, 128) == 128);
        if (i >= 7) for (int j = 0; j < 128; ++j) audioTestNextCode();
    }
    assert(firstPeak > 1000 && peak > firstPeak && peak < 30000);
    if (raw) std::fclose(raw);
    audioQuiet();
    assert(audioRunning() && audioQueued() == 0);
    for (int i = 0; i < 64; ++i) {
        music.render(block, 128, 0);
        if (i > 13) for (auto v : block) assert(v == 0);
        assert(audioSubmit(block, 128) == 128);
        if (i >= 7) for (int j = 0; j < 128; ++j) {
            const unsigned v = audioTestNextCode();
            if (i > 24) assert(v == 2048);
        }
    }
    audioQuiet();
    assert(audioStartTestTone());
    audioQuiet();
    assert(audioRunning() && audioTestNextCode() == 2048);
    audioStop();
    assert(!audioRunning());
    std::printf("Menu loop, silence, DAC midpoint, test tones and shutdown OK, peak %d\n", peak);
}

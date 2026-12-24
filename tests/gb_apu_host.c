/* Synthetic register tests for the actual APU. No ROM or hardware required. */
#include "sound.h"
#include "hw.h"
#include "regs.h"
#include <stdio.h>
#include <stdlib.h>
#include <math.h>

struct hw hw;
struct ram ram;
static unsigned checks;
static int16_t pcm[16384], other[16384];

static void check(int ok, const char *description)
{
    ++checks;
    if (!ok) { fprintf(stderr, "FAIL: %s\n", description); exit(1); }
}
static void reset(void)
{
    memset(&hw, 0, sizeof(hw));
    memset(&ram, 0, sizeof(ram));
    sound_reset();
    sound_write(RI_NR52, 0);
    sound_write(RI_NR52, 0x80);
    sound_write(RI_NR50, 0x77);
}
static void pulse(unsigned ch, byte route)
{
    reset();
    sound_write(RI_NR51, route);
    sound_write(ch ? RI_NR21 : RI_NR11, 0x80);
    sound_write(ch ? RI_NR22 : RI_NR12, 0xf0);
    sound_write(ch ? RI_NR23 : RI_NR13, 0);
    sound_write(ch ? RI_NR24 : RI_NR14, 0x87); /* 512 Hz */
}
static void capture(int16_t *out, unsigned samples)
{
    sound_begin(out, samples);
    sound_advance(samples * 128);
    check(sound_end() == samples, "exact 16384-Hz sample count");
}
static double rms(const int16_t *data, unsigned start, unsigned count)
{
    double sum = 0;
    for (unsigned i = start; i < start + count; ++i) sum += (double)data[i] * data[i];
    return sqrt(sum / count);
}
static unsigned crossings(const int16_t *data, unsigned start, unsigned count)
{
    unsigned n = 0;
    for (unsigned i = start + 1; i < start + count; ++i)
        if (data[i - 1] <= 0 && data[i] > 0) ++n;
    return n;
}
static void test_square_and_routes(void)
{
    for (unsigned ch = 0; ch < 2; ++ch) {
        const byte route = 0x11u << ch;
        pulse(ch, route); capture(pcm, 8192);
        const unsigned n = crossings(pcm, 4096, 4096);
        check(n >= 127 && n <= 129, "both pulse channels produce expected 512-Hz pitch");
        check(rms(pcm, 4096, 4096) > 4000, "pulse has sustained amplitude after DC removal");
        pulse(ch, 0); capture(pcm, 1024);
        check(rms(pcm, 0, 1024) == 0, "NR51 disconnects the channel");
        pulse(ch, 1u << ch); capture(pcm, 4096);
        pulse(ch, 16u << ch); capture(other, 4096);
        check(memcmp(pcm, other, 4096 * sizeof(*pcm)) == 0, "left and right route identically into mono");
    }
    pulse(0, 1); sound_write(RI_NR50, 0x70); capture(pcm, 8192);
    pulse(0, 16); sound_write(RI_NR50, 0x70); capture(other, 8192);
    const double ratio = rms(other, 4096, 4096) / rms(pcm, 4096, 4096);
    check(ratio > 7.98 && ratio < 8.02, "NR50 keeps independent left/right volume gains");
    pulse(0, 0); sound_begin(pcm, 1); sound_advance(64);
    sound_write(RI_NR51, 0x11); sound_advance(64);
    check(sound_end() == 1 && pcm[0] == 2880, "register write splits sample at its exact queued clock");
}
static void wave(byte level)
{
    reset(); sound_write(RI_NR51, 0x44);
    for (unsigned i = 0; i < 16; ++i) sound_write(0x30 + i, i < 8 ? 0 : 0xff);
    sound_write(RI_NR30, 0x80); sound_write(RI_NR32, level);
    sound_write(RI_NR33, 0); sound_write(RI_NR34, 0x87); /* 256 Hz */
}

static void test_constant_wave_pcm(void)
{
    reset();
    hw.cgb = 1; /* CGB software may edit wave RAM while the channel runs. */
    sound_write(RI_NR51, 0x44);
    for (unsigned r = 0x30; r <= 0x3f; ++r) sound_write(r, 0x77);
    sound_write(RI_NR30, 0x80);
    sound_write(RI_NR32, 0x20);
    sound_write(RI_NR33, 0xff);
    sound_write(RI_NR34, 0x87);
    sound_begin(pcm, 1);
    sound_advance(48);
    sound_write(RI_NR32, 0); /* Sampled voice gates a constant waveform. */
    sound_advance(18);
    sound_write(RI_NR32, 0x20);
    sound_write(0x31, 0x7f); /* At tick 67, wave index 3 fetches this F. */
    sound_write(RI_NR33, 0); /* After that fetch the timer runs slowly. */
    sound_advance(62);
    /* DAC values for the 128 clocks: 0 x 1, 7 x 47, muted x 18,
     * 7 x 1, 15 x 61. The initial analog capacitor is empty. */
    check(sound_end() == 1 && pcm[0] == -1746,
          "constant max-rate wave preserves latched sample, phase, level and RAM writes");
}
static void test_wave_and_noise(void)
{
    wave(0x20); capture(pcm, 8192);
    unsigned n = crossings(pcm, 4096, 4096);
    check(n >= 63 && n <= 65, "32-sample wave channel produces expected 256-Hz pitch");
    wave(0x40); capture(other, 8192);
    double ratio = rms(other, 4096, 4096) / rms(pcm, 4096, 4096);
    check(ratio > .45 && ratio < .49, "wave level shifts its 4-bit digital samples");
    wave(0); capture(pcm, 16384);
    check(rms(pcm, 8192, 8192) < 1, "wave mute settles to silence after high-pass transient");
    for (unsigned narrow = 0; narrow < 2; ++narrow) {
        reset(); sound_write(RI_NR51, 0x88); sound_write(RI_NR42, 0xf0);
        sound_write(RI_NR43, 0x43 | (narrow ? 8 : 0)); sound_write(RI_NR44, 0x80);
        capture(narrow ? other : pcm, 8192);
        check(rms(narrow ? other : pcm, 4096, 4096) > 2500, "LFSR noise produces sustained PCM");
    }
    check(memcmp(pcm, other, sizeof(pcm) / 2) != 0, "7-bit and 15-bit noise modes differ");
    reset(); sound_write(RI_NR51, 0x88); sound_write(RI_NR42, 0xf0);
    sound_write(RI_NR43, 0xe0); sound_write(RI_NR44, 0x80); capture(pcm, 16384);
    check(rms(pcm, 8192, 8192) < 1, "noise shifts 14/15 stop the LFSR clock");
}
static void test_modulation(void)
{
    pulse(0, 0x11); sound_write(RI_NR12, 0xf1); sound_write(RI_NR14, 0x87);
    capture(pcm, 8192);
    check(rms(pcm, 512, 512) > 3000 && rms(pcm, 7000, 1000) < 1,
          "64-Hz envelope decays to zero and stops");
    pulse(0, 0x11); sound_write(RI_NR11, 0xbf); sound_write(RI_NR14, 0xc7);
    sound_advance(4096); sound_clock();
    check(!(sound_read(RI_NR52) & 1), "256-Hz length counter disables pulse");
    pulse(0, 0x11); sound_write(RI_NR10, 0x19); sound_write(RI_NR13, 0); sound_write(RI_NR14, 0x84);
    sound_advance(3 * 4096); sound_clock();
    check(snd.sweep_shadow == 512, "128-Hz negative sweep updates period shadow");
    sound_write(RI_NR10, 0x11);
    check(!(sound_read(RI_NR52) & 1), "clearing negate after sweep disables channel");
    pulse(0, 0x11); sound_write(RI_NR10, 0x11); sound_write(RI_NR14, 0x86);
    check(!(sound_read(RI_NR52) & 1), "trigger sweep overflow disables pulse");
    pulse(0, 0x11); sound_write(RI_NR12, 0);
    check(!(sound_read(RI_NR52) & 1), "DAC disable also disables the channel");
    capture(pcm, 256); check(rms(pcm, 0, 256) == 0, "all DACs off gives exact silence");
    pulse(0, 0x11); sound_advance(2048); sound_clock();
    sound_div_reset(); check(snd.step == 1 && snd.cycles == 0, "DIV falling edge clocks sequencer");
}
static void test_timing_and_bounds(void)
{
    pulse(0, 0x11);
    unsigned total = 0;
    for (unsigned frame = 0; frame < 256; ++frame) {
        sound_begin(pcm, 280); sound_advance(35112);
        const unsigned n = sound_end();
        check(n == 274 || n == 275, "GB-frame audio cadence fits bounded host buffer"); total += n;
    }
    check(total == 70224, "256 video frames generate exactly 274.3125 samples/frame");
    int16_t guard[] = {1234, 0, 5678};
    sound_begin(guard + 1, 1); sound_advance(35112);
    check(sound_end() == 1 && guard[0] == 1234 && guard[2] == 5678, "short buffer cannot overwrite canaries");
    sound_begin(guard, 0); sound_advance(35112);
    check(sound_end() == 0 && guard[0] == 1234, "zero capacity discards output safely");
    pulse(0, 0x11); capture(other, 1024); capture(pcm, 1024);
    pulse(0, 0x11); sound_begin(NULL, 9999); sound_advance(128 * 1024);
    check(sound_end() == 0, "NULL output is valid mute"); capture(other, 1024);
    check(memcmp(pcm, other, 1024 * sizeof(*pcm)) == 0, "muting preserves every oscillator and sample clock");
    pulse(0, 0x11); capture(pcm, 8192);
    pulse(0, 0x11); sound_begin(other, 8192);
    for (unsigned i = 0; i < 8192 * 128; i += 4) { sound_advance(4); sound_clock(); }
    check(sound_end() == 8192 && memcmp(pcm, other, 8192 * sizeof(*pcm)) == 0,
          "batched and instruction-sized clock advancement are identical");
}
int main(void)
{
    check(sizeof(struct snd) == 24, "v1 saved sound structure retains exact size");
    test_square_and_routes(); test_wave_and_noise(); test_constant_wave_pcm();
    test_modulation(); test_timing_and_bounds();
    printf("PASS: %u APU checks; square 512 Hz, wave 256 Hz, four channels, mono 16384 Hz\n", checks);
    return 0;
}

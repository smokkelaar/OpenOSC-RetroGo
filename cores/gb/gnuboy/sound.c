/* Four-channel DMG/CGB APU, mono PCM at 16384 Hz. Clock periods and routing:
 * https://gbdev.io/pandocs/Audio_Registers.html
 * https://gbdev.io/pandocs/Audio_details.html
 * Piecewise-constant DAC output is integrated over each sample to reduce
 * aliasing without a per-4MHz-tick loop. The analog high-pass is modeled;
 * model-specific zombie-envelope and DMG wave-RAM corruption are not.
 */
#include "sound.h"
#include "hw.h"
#include "regs.h"

/* Unchanged public structure: embedded in existing v1 save states. */
struct snd snd;
uint32_t sound_pending;
static struct {
    uint32_t timer[4];
    uint16_t lfsr;
    byte duty[2], wave_pos, wave_sample, pulse_valid;
    byte volume[4], envelope[4], envelope_running[4];
    unsigned sample_cycles;
    int32_t integral, capacitor;
    int16_t *output;
    uint32_t capacity, count;
} audio;
enum { SampleCycles = 128, SequencerCycles = 4096 };

static byte envelope_register(unsigned ch)
{
    return ch == 0 ? R_NR12 : ch == 1 ? R_NR22 : R_NR42;
}
static byte control_register(unsigned ch)
{
    return ch == 0 ? R_NR14 : ch == 1 ? R_NR24 : ch == 2 ? R_NR34 : R_NR44;
}
static unsigned period(unsigned ch)
{
    if (ch == 0) return 2u * (2048u - (((R_NR14 & 7u) << 8) | R_NR13));
    if (ch == 1) return 2u * (2048u - (((R_NR24 & 7u) << 8) | R_NR23));
    if (ch == 2) return 2048u - (((R_NR34 & 7u) << 8) | R_NR33);
    static const byte divisor[8] = {4, 8, 16, 24, 32, 40, 48, 56};
    return (unsigned)divisor[R_NR43 & 7] << (R_NR43 >> 4);
}
static byte dac_enabled(unsigned ch)
{
    return ch == 2 ? R_NR30 & 128 : envelope_register(ch) & 0xf8;
}
static unsigned sweep_frequency(void)
{
    const unsigned delta = snd.sweep_shadow >> (R_NR10 & 7);
    if (R_NR10 & 8) {
        snd.sweep_subtracted = 1;
        return snd.sweep_shadow - delta;
    }
    return snd.sweep_shadow + delta;
}
static void sweep(void)
{
    const byte pace = (R_NR10 >> 4) & 7;
    if (snd.sweep_timer && --snd.sweep_timer) return;
    snd.sweep_timer = pace ? pace : 8;
    if (!snd.sweep_enabled || !pace) return;
    const unsigned next = sweep_frequency();
    if (next > 2047) { snd.active &= ~1u; return; }
    if (!(R_NR10 & 7)) return;
    snd.sweep_shadow = next;
    R_NR13 = next & 255;
    R_NR14 = (R_NR14 & 0xf8) | (next >> 8);
    if (sweep_frequency() > 2047) snd.active &= ~1u;
}
static void sequencer(void)
{
    if (!(R_NR52 & 128)) return;
    if ((snd.step & 1) == 0) {
        for (unsigned ch = 0; ch < 4; ++ch)
            if ((control_register(ch) & 64) && snd.length[ch] && --snd.length[ch] == 0)
                snd.active &= ~(1u << ch);
    }
    if ((snd.step & 3) == 2) sweep();
    if (snd.step == 7) {
        for (unsigned ch = 0; ch < 4; ++ch) {
            if (ch == 2 || !audio.envelope_running[ch]) continue;
            if (audio.envelope[ch] && --audio.envelope[ch]) continue;
            const byte value = envelope_register(ch), pace = value & 7;
            audio.envelope[ch] = pace ? pace : 8;
            if (!pace) continue;
            int volume = audio.volume[ch] + ((value & 8) ? 1 : -1);
            if (volume >= 0 && volume <= 15) audio.volume[ch] = volume;
            else audio.envelope_running[ch] = 0;
        }
    }
    snd.step = (snd.step + 1) & 7;
}
/* NR50 left/right gains and NR51 routing are retained until mono downmix.
 * Digital zero is the positive end of each enabled analog DAC's range. */
static int mix(void)
{
    static const byte duties[4] = {0x01, 0x81, 0x87, 0x7e};
    int left = 0, right = 0;
    if (!(R_NR52 & 128)) return 0;
    for (unsigned ch = 0; ch < 4; ++ch) {
        if (!dac_enabled(ch)) continue;
        unsigned value = 0;
        if (snd.active & (1u << ch)) {
            if (ch < 2) {
                const byte duty = ch ? R_NR21 : R_NR11;
                if ((audio.pulse_valid & (1u << ch)) &&
                    ((duties[duty >> 6] >> audio.duty[ch]) & 1)) value = audio.volume[ch];
            } else if (ch == 2) {
                const unsigned level = (R_NR32 >> 5) & 3;
                if (level) value = audio.wave_sample >> (level - 1);
            } else if (!(audio.lfsr & 1)) value = audio.volume[ch];
        }
        const int analog = 15 - (int)value * 2;
        if (R_NR51 & (1u << ch)) right += analog;
        if (R_NR51 & (16u << ch)) left += analog;
    }
    return left * (((R_NR50 >> 4) & 7) + 1) + right * ((R_NR50 & 7) + 1);
}
static void emit_sample(void)
{
    /* Peak headroom: 4 * 15 * 8 * 2 * 24 = 23040. Q8 capacitor avoids overflow. */
    const int32_t input = audio.integral * 24 * 2; /* average * 256 / 128 */
    const int32_t filtered = input - audio.capacitor;
    const int coefficient = hw.cgb ? 49992 : 64835; /* Pan Docs HPF at 16384 Hz */
    audio.capacitor = input - (int32_t)(((int64_t)filtered * coefficient) / 65536);
    int32_t sample = filtered / 256;
    if (!(R_NR52 & 128) || !(dac_enabled(0) || dac_enabled(1) || dac_enabled(2) || dac_enabled(3))) {
        sample = 0;
        audio.capacitor = 0;
    }
    if (sample < -32768) sample = -32768;
    if (sample > 32767) sample = 32767;
    if (audio.output && audio.count < audio.capacity) audio.output[audio.count++] = (int16_t)sample;
    audio.integral = 0;
    audio.sample_cycles = 0;
}

/* At maximum rate CH3 can fetch once per timing unit. Sampled voices often
 * fill wave RAM with a constant and modulate the output with register writes.
 * The RAM and period stay fixed during a sound_clock call: writes flush first. */
static byte constant_wave_at_max_rate(void)
{
    if (!(snd.active & 4) || R_NR33 != 0xff || (R_NR34 & 7) != 7) return 0xff;
    const byte value = REG(0x30);
    if ((value >> 4) != (value & 15)) return 0xff;
    for (unsigned r = 0x31; r <= 0x3f; ++r)
        if (REG(r) != value) return 0xff;
    return value & 15;
}

void sound_clock(void)
{
    unsigned remaining = sound_pending;
    if (!remaining) return;
    sound_pending = 0;
    const byte constant_wave = constant_wave_at_max_rate();
    while (remaining) {
        /* A trigger preserves the last latched sample. Process its first
         * real fetch normally if that sample differs from the constant. */
        const unsigned batch_wave = (snd.active & 4) && audio.timer[2] == 1 &&
                                    audio.wave_sample == constant_wave;
        const unsigned timed = batch_wave ? snd.active & ~4u : snd.active;
        unsigned step = SampleCycles - audio.sample_cycles;
        if (R_NR52 & 128) {
            const unsigned sequence = SequencerCycles - snd.cycles;
            if (sequence < step) step = sequence;
            for (unsigned ch = 0; ch < 4; ++ch) {
                if (!(timed & (1u << ch)) || (ch == 3 && (R_NR43 >> 4) >= 14)) continue;
                if (!audio.timer[ch]) audio.timer[ch] = period(ch);
                if (audio.timer[ch] < step) step = audio.timer[ch];
            }
        }
        if (remaining < step) step = remaining;
        audio.integral += mix() * (int)step;
        audio.sample_cycles += step;
        remaining -= step;
        if (R_NR52 & 128) {
            snd.cycles += step;
            if (batch_wave) audio.wave_pos = (audio.wave_pos + step) & 31;
            for (unsigned ch = 0; ch < 4; ++ch) {
                if (!(timed & (1u << ch)) || (ch == 3 && (R_NR43 >> 4) >= 14)) continue;
                audio.timer[ch] -= step;
                if (audio.timer[ch]) continue;
                audio.timer[ch] = period(ch);
                if (ch < 2) {
                    audio.duty[ch] = (audio.duty[ch] + 1) & 7;
                    audio.pulse_valid |= 1u << ch;
                } else if (ch == 2) {
                    audio.wave_pos = (audio.wave_pos + 1) & 31;
                    const byte data = REG(0x30 + audio.wave_pos / 2);
                    audio.wave_sample = audio.wave_pos & 1 ? data & 15 : data >> 4;
                } else {
                    const unsigned bit = (audio.lfsr ^ (audio.lfsr >> 1)) & 1;
                    audio.lfsr = (audio.lfsr >> 1) | (bit << 14);
                    if (R_NR43 & 8) audio.lfsr = (audio.lfsr & ~(1u << 6)) | (bit << 6);
                }
            }
            if (snd.cycles == SequencerCycles) { snd.cycles = 0; sequencer(); }
        }
        if (audio.sample_cycles == SampleCycles) emit_sample();
    }
}
void sound_begin(int16_t *samples, uint32_t capacity)
{
    sound_clock();
    audio.output = samples;
    audio.capacity = samples ? capacity : 0;
    audio.count = 0;
}
uint32_t sound_end(void)
{
    sound_clock();
    const uint32_t count = audio.count;
    audio.output = NULL;
    audio.capacity = 0;
    return count;
}
void sound_div_reset(void)
{
    sound_clock();
    if (snd.cycles >= SequencerCycles / 2) sequencer();
    snd.cycles = 0;
}
byte sound_read(byte r)
{
    static const byte unused[0x17] = {
        0x80, 0x3f, 0, 0xff, 0xbf, 0xff, 0x3f, 0, 0xff, 0xbf, 0x7f, 0xff,
        0x9f, 0xff, 0xbf, 0xff, 0xff, 0, 0, 0xbf, 0, 0, 0x70
    };
    sound_clock();
    if (r == RI_NR52) return 0x70 | (R_NR52 & 128) | snd.active;
    if (r >= 0x30) return hw.cgb || !(snd.active & 4) ? REG(r) : 0xff;
    if (r > RI_NR52) return 0xff;
    return REG(r) | unused[r - RI_NR10];
}
static void trigger(unsigned ch)
{
    if (!snd.length[ch]) {
        snd.length[ch] = ch == 2 ? 256 : 64;
        if ((control_register(ch) & 64) && (snd.step & 1)) --snd.length[ch];
    }
    if (dac_enabled(ch)) snd.active |= 1u << ch;
    else snd.active &= ~(1u << ch);
    audio.timer[ch] = period(ch) + (ch < 2 ? audio.timer[ch] & 1 : 0);
    if (ch == 2) audio.wave_pos = 0;
    else {
        const byte env = envelope_register(ch), pace = env & 7;
        audio.volume[ch] = env >> 4;
        audio.envelope[ch] = (pace ? pace : 8) + (snd.step == 7);
        audio.envelope_running[ch] = 1;
        if (ch == 3) audio.lfsr = 0x7fff;
    }
    if (ch != 0) return;
    const byte pace = (R_NR10 >> 4) & 7, shift = R_NR10 & 7;
    snd.sweep_shadow = ((R_NR14 & 7) << 8) | R_NR13;
    snd.sweep_timer = pace ? pace : 8;
    snd.sweep_enabled = pace || shift;
    snd.sweep_subtracted = 0;
    if (shift && sweep_frequency() > 2047) snd.active &= ~1u;
}
void sound_write(byte r, byte b)
{
    sound_clock();
    if (r >= 0x30) {
        if (hw.cgb || !(snd.active & 4)) REG(r) = b;
        return;
    }
    if (r == RI_NR52) {
        if ((R_NR52 & 128) && !(b & 128)) {
            memset(ram.hi + 0x10, 0, 0x17);
            memset(&snd, 0, sizeof(snd));
            memset(audio.timer, 0, sizeof(audio.timer));
            audio.duty[0] = audio.duty[1] = audio.wave_pos = audio.wave_sample = audio.pulse_valid = 0;
            memset(audio.envelope_running, 0, sizeof(audio.envelope_running));
        }
        R_NR52 = b & 128;
        return;
    }
    if (r > RI_NR52) return;
    /* DMG allows length counters to be written even while powered off. */
    if (!(R_NR52 & 128)) {
        if (hw.cgb) return;
        if (r == RI_NR11) snd.length[0] = 64 - (b & 63);
        else if (r == RI_NR21) snd.length[1] = 64 - (b & 63);
        else if (r == RI_NR31) snd.length[2] = 256 - b;
        else if (r == RI_NR41) snd.length[3] = 64 - (b & 63);
        return;
    }
    const byte old = REG(r);
    REG(r) = b;
    switch (r) {
    case RI_NR10: if (!(b & 8) && snd.sweep_subtracted) snd.active &= ~1u; break;
    case RI_NR11: snd.length[0] = 64 - (b & 63); break;
    case RI_NR21: snd.length[1] = 64 - (b & 63); break;
    case RI_NR31: snd.length[2] = 256 - b; break;
    case RI_NR41: snd.length[3] = 64 - (b & 63); break;
    case RI_NR12: if (!(b & 0xf8)) snd.active &= ~1u; break;
    case RI_NR22: if (!(b & 0xf8)) snd.active &= ~2u; break;
    case RI_NR30: if (!(b & 0x80)) snd.active &= ~4u; break;
    case RI_NR42: if (!(b & 0xf8)) snd.active &= ~8u; break;
    case RI_NR14: case RI_NR24: case RI_NR34: case RI_NR44: {
        const unsigned ch = r == RI_NR14 ? 0 : r == RI_NR24 ? 1 : r == RI_NR34 ? 2 : 3;
        if (!(old & 64) && (b & 64) && (snd.step & 1) && snd.length[ch] && --snd.length[ch] == 0)
            snd.active &= ~(1u << ch);
        if (b & 128) trigger(ch);
        break;
    }
    }
}
/* New oscillators were absent from v1 saves. Preserve its structure/size and
 * reconstruct audio phase while keeping saved length/sweep state untouched. */
void sound_restore(void)
{
    memset(&audio, 0, sizeof(audio));
    sound_pending = 0;
    audio.lfsr = 0x7fff;
    for (unsigned ch = 0; ch < 4; ++ch) {
        audio.timer[ch] = period(ch);
        if (ch == 2) continue;
        const byte value = envelope_register(ch), pace = value & 7;
        audio.volume[ch] = value >> 4;
        audio.envelope[ch] = pace ? pace : 8;
        audio.envelope_running[ch] = 1;
    }
    snd.step &= 7;
    snd.active &= 15;
}
void sound_reset(void)
{
    static const byte dmg_wave[16] = {
        0xac, 0xdd, 0xda, 0x48, 0x36, 0x02, 0xcf, 0x16,
        0x2c, 0x04, 0xe5, 0x2c, 0xac, 0xdd, 0xda, 0x48
    };
    memset(&snd, 0, sizeof(snd));
    memcpy(ram.hi + 0x30, dmg_wave, 16);
    if (hw.cgb)
        for (unsigned i = 0; i < 16; ++i) REG(0x30 + i) = i & 1 ? 255 : 0;
    R_NR12 = 0xf3;
    R_NR50 = 0x77;
    R_NR51 = 0xf3;
    R_NR52 = 0x80;
    snd.active = 1;
    snd.length[0] = 1;
    sound_restore();
}

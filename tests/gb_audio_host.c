/* Host integration harness for the real GnuBoy adapter and a caller-owned ROM.
 * No game data is embedded. Optional PCM output belongs outside source control.
 * Build/run through gb_audio_host.py, or link this with the C sources in
 * cores/gb and cores/gb/gnuboy. This tests PCM, not the physical scope output. */
#include "retrogo/core.h"
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern enum RgResult rg_open(const RgHost *, uint32_t);
extern enum RgResult rg_run(uint32_t, const uint16_t **, RgAudioFrame *);
extern uint32_t rg_save(enum RgSaveKind, void *, uint32_t);
extern enum RgResult rg_load(enum RgSaveKind, const void *, uint32_t);

typedef struct {
    FILE *rom;
    uint32_t bytes, frame;
    unsigned reads;
} Context;

typedef struct {
    uint32_t before[4];
    int16_t samples[RG_AUDIO_FRAME_CAPACITY];
    uint32_t after[4];
} GuardedAudio;

typedef struct {
    uint64_t count, nonzero, clips, crossings, changes;
    double sum, squares;
    int minimum, maximum, previous;
    unsigned distinct;
    unsigned char seen[65536];
    uint64_t hash;
} Statistics;

static unsigned checks;
static void require(int condition, const char *description)
{
    ++checks;
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", description);
        exit(2);
    }
}

static int read_rom(void *opaque, uint32_t offset, void *out, uint32_t bytes)
{
    Context *context = opaque;
    if (offset > context->bytes || bytes > context->bytes - offset) return 1;
    ++context->reads;
    return fseek(context->rom, (long)offset, SEEK_SET) ||
           fread(out, 1, bytes, context->rom) != bytes;
}

static uint32_t seconds(void *opaque)
{
    Context *context = opaque;
    return (uint32_t)((uint64_t)context->frame * 35112u / 2097152u);
}

static void stats_init(Statistics *stats)
{
    memset(stats, 0, sizeof(*stats));
    stats->minimum = 32767;
    stats->maximum = -32768;
    stats->hash = UINT64_C(14695981039346656037);
}

static void collect(Statistics *stats, const int16_t *samples, unsigned count)
{
    for (unsigned i = 0; i < count; ++i) {
        const int value = samples[i];
        if (value < stats->minimum) stats->minimum = value;
        if (value > stats->maximum) stats->maximum = value;
        stats->sum += value;
        stats->squares += (double)value * value;
        stats->nonzero += value != 0;
        stats->clips += value <= -32760 || value >= 32760;
        if (stats->count) {
            stats->crossings += (value >= 0) != (stats->previous >= 0);
            stats->changes += value != stats->previous;
        }
        stats->previous = value;
        ++stats->count;
        const uint16_t code = (uint16_t)value;
        if (!stats->seen[code]) {
            stats->seen[code] = 1;
            ++stats->distinct;
        }
        stats->hash ^= code & 255;
        stats->hash *= UINT64_C(1099511628211);
        stats->hash ^= code >> 8;
        stats->hash *= UINT64_C(1099511628211);
    }
}

static double ac_rms(const Statistics *stats)
{
    if (!stats->count) return 0;
    const double mean = stats->sum / stats->count;
    return sqrt(fmax(0, stats->squares / stats->count - mean * mean));
}

static unsigned run_frame(Context *context, unsigned capacity, int muted,
                          GuardedAudio *buffer, const uint16_t **pixels)
{
    memset(buffer, 0x5a, sizeof(*buffer));
    RgAudioFrame audio = {buffer->samples, capacity, UINT32_MAX};
    require(rg_run(0, pixels, muted ? NULL : &audio) == RG_OK, "rg_run succeeds");
    ++context->frame;
    require(*pixels != NULL, "video frame is present");
    for (unsigned i = 0; i < 4; ++i) {
        require(buffer->before[i] == 0x5a5a5a5a, "leading audio guard intact");
        require(buffer->after[i] == 0x5a5a5a5a, "trailing audio guard intact");
    }
    if (muted) {
        for (unsigned i = 0; i < RG_AUDIO_FRAME_CAPACITY; ++i)
            require(buffer->samples[i] == 0x5a5a, "NULL audio writes no samples");
        return 0;
    }
    require(audio.frames <= capacity, "reported samples fit caller capacity");
    for (unsigned i = audio.frames; i < RG_AUDIO_FRAME_CAPACITY; ++i)
        require(buffer->samples[i] == 0x5a5a, "no write beyond reported PCM");
    return audio.frames;
}

static uint64_t video_hash(const uint16_t *pixels)
{
    uint64_t hash = UINT64_C(14695981039346656037);
    for (unsigned i = 0; i < 160 * 144; ++i) {
        hash ^= pixels[i];
        hash *= UINT64_C(1099511628211);
    }
    return hash;
}

static void print_stats(const char *name, const Statistics *stats)
{
    printf("\"%s\":{\"samples\":%" PRIu64 ",\"nonzero\":%" PRIu64
           ",\"minimum\":%d,\"maximum\":%d,\"ac_rms\":%.9g,"
           "\"mean\":%.9g,\"clipped\":%" PRIu64 ",\"zero_crossings\":%" PRIu64
           ",\"changes\":%" PRIu64 ",\"distinct\":%u,\"fnv64\":\"%016" PRIx64 "\"}",
           name, stats->count, stats->nonzero, stats->minimum, stats->maximum,
           ac_rms(stats), stats->count ? stats->sum / stats->count : 0,
           stats->clips, stats->crossings, stats->changes, stats->distinct, stats->hash);
}

int main(int argc, char **argv)
{
    if (argc < 2 || argc > 4) {
        fprintf(stderr, "usage: gb_audio_host ROM [FRAMES>=1800] [PRIVATE_PCM_OUTPUT]\n");
        return 1;
    }
    const unsigned frames = argc >= 3 ? (unsigned)strtoul(argv[2], NULL, 10) : 2700;
    require(frames >= 1800 && frames <= 36000, "capture is 1800..36000 video frames");
    require(RG_AUDIO_RATE == 16384, "PCM rate is 16384 Hz");
    require(RG_AUDIO_FRAME_CAPACITY >= 275, "capacity holds one Game Boy frame");
    Context context = {0};
    context.rom = fopen(argv[1], "rb");
    require(context.rom != NULL, "ROM opens read-only");
    require(!fseek(context.rom, 0, SEEK_END), "ROM length seek");
    const long length = ftell(context.rom);
    require(length >= 32768 && length <= 8388608, "ROM length in core limits");
    context.bytes = (uint32_t)length;
    RgHost host = {.context = &context, .read_rom = read_rom, .seconds = seconds};
    require(rg_open(&host, context.bytes) == RG_OK, "real adapter accepts ROM");
    FILE *pcm = argc == 4 ? fopen(argv[3], "wb") : NULL;
    require(argc != 4 || pcm != NULL, "optional private PCM output opens");
    Statistics *late = calloc(1, sizeof(*late));
    Statistics *early = calloc(1, sizeof(*early));
    require(late && early, "host statistics allocated");
    stats_init(late);
    stats_init(early);
    GuardedAudio buffer;
    const uint16_t *pixels = NULL;
    uint64_t samples = 0;
    unsigned minimum_count = UINT32_MAX, maximum_count = 0;
    unsigned first_nonzero = UINT32_MAX, audible_blocks = 0;
    uint64_t block_energy = 0;
    for (unsigned frame = 0; frame < frames; ++frame) {
        const unsigned count = run_frame(&context, RG_AUDIO_FRAME_CAPACITY, 0, &buffer, &pixels);
        require(count >= 273 && count <= 276, "video frame emits expected PCM duration");
        if (count < minimum_count) minimum_count = count;
        if (count > maximum_count) maximum_count = count;
        samples += count;
        for (unsigned i = 0; i < count; ++i) {
            const int sample = buffer.samples[i];
            if (sample && first_nonzero == UINT32_MAX) first_nonzero = frame;
            if (frame >= 600) block_energy += (uint64_t)((int64_t)sample * sample);
        }
        if (frame >= 600) collect(late, buffer.samples, count);
        else collect(early, buffer.samples, count);
        if (frame >= 600 && (frame + 1) % 60 == 0) {
            audible_blocks += block_energy > 10000;
            block_energy = 0;
        }
        if (pcm) require(fwrite(buffer.samples, sizeof(int16_t), count, pcm) == count,
                         "private PCM output write");
    }
    if (pcm) require(!fclose(pcm), "private PCM output closes");
    const double expected = (double)frames * 35112.0 / 128.0;
    require(fabs((double)samples - expected) <= 2, "long-run PCM timing has no drift");
    require(ac_rms(late) > 10, "title/intro after ten seconds is non-silent AC audio");
    require(late->maximum - late->minimum > 100, "audio has meaningful amplitude range");
    require(late->distinct > 8 && late->changes > 1000, "PCM varies beyond a startup click");
    require(late->clips * 100 < late->count, "less than one percent hard clipping");
    require(audible_blocks >= 5, "at least five later one-second blocks contain audio");

    /* Compare emulated video progression, not sample identity: legacy state V1
     * intentionally rebuilds oscillator phase when loaded. */
    const unsigned saved_frame = context.frame;
    const uint32_t state_bytes = rg_save(RG_STATE, NULL, 0);
    require(state_bytes > 0 && state_bytes <= RG_SNAPSHOT_CAPACITY, "savestate fits runtime capacity");
    void *state = malloc(state_bytes);
    require(state != NULL && rg_save(RG_STATE, state, state_bytes) == state_bytes,
            "capture actual core savestate");
    for (unsigned i = 0; i < 180; ++i)
        run_frame(&context, RG_AUDIO_FRAME_CAPACITY, 0, &buffer, &pixels);
    const uint64_t reference_video = video_hash(pixels);
    require(rg_load(RG_STATE, state, state_bytes) == RG_OK, "restore actual core savestate");
    context.frame = saved_frame;
    for (unsigned i = 0; i < 180; ++i)
        run_frame(&context, RG_AUDIO_FRAME_CAPACITY, 1, &buffer, &pixels);
    require(video_hash(pixels) == reference_video, "muted playback preserves game progression after restore");
    stats_init(early);
    for (unsigned i = 0; i < 180; ++i) {
        const unsigned count = run_frame(&context, RG_AUDIO_FRAME_CAPACITY, 0, &buffer, &pixels);
        collect(early, buffer.samples, count);
    }
    require(ac_rms(early) > 10, "PCM resumes after mute and restore");
    run_frame(&context, 1, 0, &buffer, &pixels);
    run_frame(&context, 0, 0, &buffer, &pixels);
    require(rg_load(RG_STATE, state, state_bytes - 1) == RG_BAD_SAVE,
            "truncated savestate is rejected");
    free(state);
    require(!fclose(context.rom), "read-only ROM closes");
    printf("{\"status\":\"passed\",\"checks\":%u,\"frames\":%u,"
           "\"emulated_seconds\":%.9g,\"sample_rate_hz\":%u,\"mono\":true,"
           "\"samples\":%" PRIu64 ",\"expected_samples\":%.9g,"
           "\"samples_per_frame_min\":%u,\"samples_per_frame_max\":%u,"
           "\"first_nonzero_frame\":%u,\"audible_late_blocks\":%u,"
           "\"rom_bank_reads\":%u,\"mute_restore_video_match\":true,",
           checks, frames, frames * 35112.0 / 2097152.0, RG_AUDIO_RATE, samples, expected,
           minimum_count, maximum_count, first_nonzero, audible_blocks, context.reads);
    print_stats("after_ten_seconds", late);
    printf(",");
    print_stats("after_mute_restore", early);
    printf("}\n");
    free(late);
    free(early);
    return 0;
}

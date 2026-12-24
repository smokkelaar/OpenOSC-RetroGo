// Compile in the repository root:
// cc -std=c11 -O2 -Iinclude -Icores/gb tests/gb_sram_clock.c cores/gb/adapter.c cores/gb/gnuboy/*.c -lm -o /tmp/gb-sram-clock
// Run without arguments for synthetic RTC and non-RTC cartridges, or supply
// a caller-owned ROM and optionally the raw SRAM from a verified save.
#include "retrogo/core.h"
#include "gnuboy/rtc.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern enum RgResult rg_open(const RgHost *, uint32_t);
extern enum RgResult rg_run(uint32_t, const uint16_t **, RgAudioFrame *);
extern uint32_t rg_save(enum RgSaveKind, void *, uint32_t);
extern enum RgResult rg_load(enum RgSaveKind, const void *, uint32_t);
static uint8_t *rom;
static uint32_t length, now;

static int read_rom(void *unused, uint32_t offset, void *out, uint32_t size) {
    (void)unused;
    if (offset > length || size > length - offset) return 1;
    memcpy(out, rom + offset, size);
    return 0;
}
static uint32_t seconds(void *unused) { (void)unused; return now; }
static uint8_t *file_bytes(const char *path, uint32_t *size) {
    FILE *f = fopen(path, "rb");
    assert(f && !fseek(f, 0, SEEK_END));
    long bytes = ftell(f);
    assert(bytes > 0 && bytes <= 8 * 1024 * 1024 && !fseek(f, 0, SEEK_SET));
    *size = (uint32_t)bytes;
    uint8_t *out = malloc(*size);
    assert(out && fread(out, 1, *size, f) == *size && !fclose(f));
    return out;
}
static void check_restore(const char *save_path) {
    const unsigned type = rom[0x147], clock = type == 0x0f || type == 0x10;
    const RgHost host = {.read_rom = read_rom, .seconds = seconds};
    now = 117;
    assert(rg_open(&host, length) == RG_OK);
    const uint16_t *pixels;
    assert(rg_run(0, &pixels, NULL) == RG_OK);
    const uint32_t n = rg_save(RG_SRAM, NULL, 0);
    const uint32_t snapshot_size = rg_save(RG_STATE, NULL, 0);
    assert(n >= sizeof(struct rtc) && snapshot_size <= RG_SNAPSHOT_CAPACITY);
    uint8_t *saved = malloc(n), *got = malloc(n), *snapshot = malloc(snapshot_size);
    assert(saved && got && snapshot);
    if (save_path) {
        uint32_t bytes;
        uint8_t *old = file_bytes(save_path, &bytes);
        assert(bytes == n);
        memcpy(saved, old, bytes);
        free(old);
    } else {
        assert(rg_save(RG_SRAM, saved, n) == n);
        /* Verify cart data with a nonuniform payload, including the last byte. */
        for (unsigned i = sizeof(struct rtc); i < n; ++i) saved[i] = (uint8_t)(i * 13);
    }
    for (unsigned pass = 0; pass < 2; ++pass) {
        now += 121;
        if (pass == 0) assert(rg_load(RG_SRAM, saved, n) == RG_OK);
        else assert(rg_load(RG_STATE, snapshot, snapshot_size) == RG_OK);
        assert(rg_save(RG_SRAM, got, n) == n);
        if (clock) {
            const struct rtc *restored = (const struct rtc *)got;
            assert(restored->epoch == now && restored->s == ((struct rtc *)saved)->s);
            assert(!memcmp(saved + sizeof(*restored), got + sizeof(*restored), n - sizeof(*restored)));
            now += 5;
            assert(rg_save(RG_SRAM, got, n) == n);
            assert(restored->epoch == now && restored->s == (((struct rtc *)saved)->s + 5) % 60);
        } else {
            if (memcmp(saved, got, n)) {
                for (uint32_t i = 0; i < n; ++i) {
                    if (saved[i] != got[i]) {
                        fprintf(stderr, "cartridge %02X, %s restore: byte %u changed %02X -> %02X\n",
                                type, pass ? "state" : "SRAM", i, saved[i], got[i]);
                        break;
                    }
                }
                exit(2);
            }
        }
        if (!pass) {
            memcpy(saved, got, n);
            assert(rg_save(RG_STATE, snapshot, snapshot_size) == snapshot_size);
        }
    }
    printf("cartridge %02X: SRAM and snapshot restore OK (%u SRAM bytes)\n",type,n);
    free(saved); free(got); free(snapshot);
}
int main(int argc, char **argv) {
    if (argc > 3) return 1;
    if (argc >= 2) {
        rom = file_bytes(argv[1], &length);
        check_restore(argc == 3 ? argv[2] : NULL);
        free(rom);
    } else {
        const uint8_t types[] = {0x13, 0x1b, 0x10};
        length = 32768;
        rom = calloc(length, 1);
        assert(rom);
        for (unsigned t = 0; t < sizeof(types); ++t) {
            rom[0x147] = types[t];
            rom[0x149] = 3;
            uint8_t checksum = 0;
            for (unsigned i = 0x134; i < 0x14d; ++i) checksum -= rom[i] + 1;
            rom[0x14d] = checksum;
            check_restore(NULL);
        }
        free(rom);
    }
}

/* Run with the real GB core, as described in README.txt. */
#include "retrogo/core.h"
#include "cpu.h"
#include "lcd.h"
#include "regs.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern enum RgResult rg_open(const RgHost *, uint32_t);
extern enum RgResult rg_run(uint32_t, const uint16_t **, RgAudioFrame *);
extern uint32_t rg_save(enum RgSaveKind, void *, uint32_t);
extern enum RgResult rg_load(enum RgSaveKind, const void *, uint32_t);

enum { BankSize = 16384, Sentinel = 0xa5a5, FramePixels = GB_WIDTH * GB_HEIGHT };
static uint8_t test_rom[4 * BankSize];
/* The extra frame contains any stale scanline writes even on a build without ASan. */
static uint16_t display[2 * FramePixels];
static unsigned reads[4];
static int fail_bank_once = -1;

static int read_rom(void *ctx, uint32_t offset, void *out, uint32_t len)
{
    (void)ctx;
    if (offset > sizeof(test_rom) || len > sizeof(test_rom) - offset) return 1;
    ++reads[offset / BankSize];
    if ((int)(offset / BankSize) == fail_bank_once) {
        fail_bank_once = -1;
        return 1;
    }
    memcpy(out, test_rom + offset, len);
    return 0;
}

static uint32_t now(void *ctx) { (void)ctx; return 0; }

static void open_game(void)
{
    const RgHost host = {.read_rom = read_rom, .seconds = now};
    assert(rg_open(&host, sizeof(test_rom)) == RG_OK);
    fb.ptr = (byte *)display;
    lcdc_change(R_LCDC & ~0x80);
    lcdc_change(R_LCDC | 0x80);
}

static void advance_to(unsigned row, unsigned mode)
{
    for (unsigned ticks = 0; ticks < 40000; ++ticks) {
        if (R_LY == row && (unsigned)(R_STAT & 3) == mode) return;
        assert(cpu_emulate(4) > 0);
    }
    fprintf(stderr, "LCD did not reach line %u, mode %u\n", row, mode);
    exit(2);
}

static int restore_at(unsigned saved_row, unsigned mode, unsigned live_row, int cold)
{
    open_game();
    advance_to(saved_row, mode);
    writeb(0x2000, 3);
    const uint32_t n = rg_save(RG_STATE, NULL, 0);
    assert(n && n <= RG_SNAPSHOT_CAPACITY);
    void *state = malloc(n);
    assert(state && rg_save(RG_STATE, state, n) == n);
    if (cold) open_game();
    else writeb(0x2000, 1);
    advance_to(live_row, 2);

    const unsigned bank_reads = reads[3];
    if (cold) {
        fail_bank_once = 3;
        const uint32_t live_size = rg_save(RG_STATE, NULL, 0);
        void *before = malloc(live_size), *after = malloc(live_size);
        assert(before && after && rg_save(RG_STATE, before, live_size) == live_size);
        assert(rg_load(RG_STATE, state, n) == RG_ROM_IO);
        assert(rg_save(RG_STATE, after, live_size) == live_size);
        assert(!memcmp(before, after, live_size));
        assert(readb(0x4000) == test_rom[BankSize]);
        free(before);
        free(after);
    }
    assert(rg_load(RG_STATE, state, n) == RG_OK);
    assert(readb(0x4000) == 0x33);
    if (cold) assert(reads[3] > bank_reads);
    free(state);
    memset(display, 0xa5, sizeof(display));
    /* The PPU renders when leaving mode 2. Mode 3 or 0 means the saved
     * line has already been drawn. The first draw after VBlank is line 0. */
    const unsigned first = saved_row >= GB_HEIGHT ? 0 :
                           mode == 2 ? saved_row : (saved_row + 1) % GB_HEIGHT;
    advance_to(first, 3);
    int rows_written = 0;
    for (unsigned row = 0; row < GB_HEIGHT; ++row)
        if (display[row * GB_WIDTH] != Sentinel) ++rows_written;
    const int first_ok = rows_written == 1 && display[first * GB_WIDTH] != Sentinel;

    const uint16_t *frame = NULL;
    assert(rg_run(0, &frame, NULL) == RG_OK && frame);
    size_t overwritten = 0;
    for (unsigned i = FramePixels; i < 2 * FramePixels; ++i)
        if (display[i] != Sentinel) ++overwritten;
    printf("%s restore: saved LY=%u mode=%u, previous LY=%u, first row %u %s, "
           "%zu guard pixels overwritten\n", cold ? "cold" : "warm",
           saved_row, mode, live_row, first, first_ok ? "OK" : "wrong", overwritten);
    return first_ok && !overwritten;
}

int main(void)
{
    /* A four-bank MBC1 cartridge with a two-byte tight loop in fixed ROM. */
    test_rom[0x100] = 0x18;
    test_rom[0x101] = 0xfe;
    test_rom[0x147] = 3;
    test_rom[0x148] = 1;
    test_rom[0x149] = 3;
    for (unsigned i = 0x134; i < 0x14d; ++i) test_rom[0x14d] -= test_rom[i] + 1;
    test_rom[3 * BankSize] = 0x33;
    int ok = restore_at(8, 2, 137, 0);
    ok &= restore_at(115, 3, 5, 0);
    ok &= restore_at(17, 0, 139, 1);
    ok &= restore_at(149, 1, 90, 1);
    return ok ? 0 : 1;
}

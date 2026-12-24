#ifndef __SOUND_H__
#define __SOUND_H__
#include "defs.h"

struct snd {
    uint32_t cycles, step;
    uint16_t length[4], sweep_shadow;
    byte active, sweep_timer, sweep_enabled, sweep_subtracted;
};

extern struct snd snd;
extern uint32_t sound_pending;
/* A CPU unit is two APU clocks. Flush queued instruction time before writes. */
static inline void sound_advance(unsigned cycles) { sound_pending += cycles; }
void sound_begin(int16_t *samples, uint32_t capacity);
uint32_t sound_end(void);
void sound_restore(void);
void sound_div_reset(void);

void sound_write(byte r, byte b);
byte sound_read(byte r);
void sound_reset(void);
void sound_clock(void);

#endif

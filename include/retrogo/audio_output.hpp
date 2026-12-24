#pragma once
#include <cstdint>

namespace retrogo {
inline constexpr unsigned AudioSampleRate = 16384;
inline constexpr unsigned AudioQueueCapacity = 4096;
inline constexpr unsigned AudioPrebufferSamples = 512;

// Explicit opt-in only. ZT703S: mono PCM through the generator jack (DAC2/PA6),
// not the built-in DMM buzzer. Use AC coupling and an external powered speaker
// or amplifier; this is not a headphone/speaker power output. ZT706S returns
// false without touching PA6 (its power key).
// Call from the foreground. Quiet on pause, stop before a clock change,
// disabling the generator or handing control back to OpenOSC.
bool audioStart();
void audioStop();
// Discard queued audio while keeping DAC bias and timer active.
void audioQuiet();
bool audioRunning();
// Nonblocking. Returns the accepted prefix; excess samples are dropped.
unsigned audioSubmit(const int16_t *samples, unsigned count);
unsigned audioQueued();
// Manual, bounded check of the game DAC path. Quiet after the buffer drains.
bool audioStartTestTone();

#ifdef RETROGO_AUDIO_TEST
// Test the production queue and timer arithmetic without peripheral access.
uint16_t audioTestNextCode();
bool audioTestClock(uint32_t timerHz);
uint32_t audioTestNextReload();
#endif
}

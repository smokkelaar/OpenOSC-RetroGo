#pragma once
#include <cstdint>

namespace retrogo {
// The game submits signed mono PCM at RG_AUDIO_RATE. The USB interrupt pulls
// a 16 kHz stream. Both sides are nonblocking; an underrun produces silence.
unsigned usbPcmSubmit(const int16_t *samples, unsigned count);
void usbAudioFill(int16_t *destination, uint16_t count);
// Drop queued sound on pause, exit and USB streaming session changes.
void usbPcmReset();
}

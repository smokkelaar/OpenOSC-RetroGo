#pragma once
#include <cstdint>

namespace retrogo {
// Native Game Boy samples. Covers a 50 ms foreground stall with some margin.
constexpr unsigned UsbPcmLead = 896;
// Keep extra audio in reserve only while a flash checkpoint is in progress.
constexpr unsigned UsbPcmCheckpointLead = 3072;
// The game submits signed mono PCM at RG_AUDIO_RATE. The USB interrupt pulls
// a 16 kHz stream. Both sides are nonblocking; an underrun produces silence.
unsigned usbPcmSubmit(const int16_t *samples, unsigned count);
unsigned usbPcmQueued();
bool usbPcmNeedsFrame(unsigned lead = UsbPcmLead);
void usbAudioFill(int16_t *destination, uint16_t count);
// Drop queued sound on pause, exit and USB streaming session changes.
void usbPcmReset();
}

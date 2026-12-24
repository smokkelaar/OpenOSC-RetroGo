#pragma once

namespace retrogo {
// Independent of the analog generator. The USB host starts/stops capture.
bool usbAudioStart();
void usbAudioStop();
bool usbAudioStreaming();
bool usbAudioHostClockActive();
void usbAudioIrq();
}

#pragma once
#include "retrogo/radio_dcf77.hpp"
#include "retrogo/radio_receiver.hpp"
#include "retrogo/radio_tuner.hpp"
#include "retrogo/video.hpp"

namespace retrogo {
struct RadioStatus {
    double hz = 0;
    float correction = 0, carrier = 0;
    bool locked = false, sound = false, overload = false;
    RadioMode mode = RadioMode::Am;
    unsigned volume = 100, millivolts = 20, load = 0;
    uint32_t gaps = 0;
    const char *battery = "", *notice = "";
    const Dcf77::Status *clock = nullptr; // Shown instead of the spectrum.
};
void drawRadio(Canvas &canvas, const RadioTuner &tuner, const RadioSpectrum &spectrum, const RadioStatus &status);
}

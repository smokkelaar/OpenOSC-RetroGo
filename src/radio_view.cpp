#include "retrogo/radio_view.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace retrogo {
namespace {
constexpr uint16_t Background = 0x0883, Panel = 0x10e6, Grid = 0x1948, Trace = 0x2d33;
constexpr uint16_t Text = 0xe77d, Muted = 0x9d96, Accent = 0x5f3a, Alert = 0xfe90, Cursor = 0xfd20;
constexpr unsigned PlotTop = 88, PlotHeight = 92, PlotBottom = PlotTop + PlotHeight;
constexpr float Span = 60; // dB from the bottom to the top of the plot.

unsigned column(float hz, const RadioBand &band) {
    return unsigned(std::clamp((hz - band.low) / (band.high - band.low) * float(Canvas::Width), 0.f, float(Canvas::Width - 1)));
}

void right(Canvas &canvas, unsigned edge, unsigned y, const char *text, uint16_t color) {
    canvas.text(edge - 6 * std::strlen(text), y, text, color);
}

void plot(Canvas &canvas, const RadioTuner &tuner, const RadioSpectrum &spectrum, double tuned) {
    const auto &band = tuner.band();
    canvas.rect(0, PlotTop, Canvas::Width, PlotHeight, Panel);
    const float width = band.high - band.low;
    const unsigned step = width > 1500000 ? 300 : width > 1000000 ? 200 : 20;
    for (unsigned khz = unsigned(std::ceil(band.low / 1000 / float(step))) * step; float(khz) * 1000 <= band.high; khz += step) {
        const unsigned x = column(float(khz) * 1000, band);
        canvas.rect(x, PlotTop, 1, PlotHeight, Grid);
        char label[8];
        std::snprintf(label, sizeof label, "%u", khz);
        const unsigned half = 3 * std::strlen(label);
        canvas.text(std::clamp(x, half + 1, Canvas::Width - half - 1) - half, PlotBottom + 3, label, Muted);
    }
    if (!spectrum.ready()) {
        canvas.text(118, PlotTop + 42, "LISTENING...", Muted);
        return;
    }
    // The floor of the quietest part of the band sits just above the bottom.
    float floor = 200;
    for (unsigned i = 0; i < 16; ++i) floor = std::min(floor, spectrum.floorAt(band.low + width * (float(i) + 0.5f) / 16));
    const float bottom = floor - 4;
    const auto height = [bottom](float level) {
        return unsigned(std::clamp((level - bottom) / Span, 0.f, 1.f) * float(PlotHeight - 8));
    };
    for (unsigned x = 0; x < Canvas::Width; ++x) {
        const float from = band.low + width * float(x) / Canvas::Width;
        const unsigned h = height(spectrum.level(from, from + width / Canvas::Width));
        canvas.rect(x, PlotBottom - h, 1, h, Trace);
        if (h) canvas.rect(x, PlotBottom - h, 1, 1, Accent);
    }
    const unsigned cursor = column(float(tuned), band);
    canvas.rect(cursor, PlotTop, 1, PlotHeight, Cursor);
    canvas.rect(cursor ? cursor - 2 : 0, PlotTop - 4, 5, 4, Cursor);
    // A tick above each signal the up and down keys can reach.
    for (unsigned i = 0; i < spectrum.signals(); ++i) {
        const auto &signal = spectrum.signal(i);
        if (signal.hz < band.low || signal.hz > band.high) continue;
        const unsigned x = column(signal.hz, band);
        const unsigned h = height(spectrum.level(signal.hz - spectrum.binHz(), signal.hz + spectrum.binHz()));
        canvas.rect(x ? x - 1 : 0, PlotBottom - h - 6, 3, 4, signal.raster ? Text : Muted);
    }
}

void centre(Canvas &canvas, unsigned y, const char *text, uint16_t color, unsigned scale = 1) {
    canvas.text((Canvas::Width - 6 * scale * std::strlen(text)) / 2, y, text, color, scale);
}

// DCF77 in plain words: the time, the date and the bits they came from.
void timeSignal(Canvas &canvas, const Dcf77::Status &clock, bool audible) {
    constexpr const char *Days[] = {"MONDAY", "TUESDAY", "WEDNESDAY", "THURSDAY", "FRIDAY", "SATURDAY", "SUNDAY"};
    constexpr const char *Months[] = {"JANUARY", "FEBRUARY", "MARCH", "APRIL", "MAY", "JUNE", "JULY", "AUGUST",
                                      "SEPTEMBER", "OCTOBER", "NOVEMBER", "DECEMBER"};
    char line[56];
    canvas.rect(0, PlotTop, Canvas::Width, PlotHeight + 12, Panel);
    const auto &time = clock.time;
    if (clock.valid) {
        std::snprintf(line, sizeof line, "%02u:%02u:%02u", time.hour, time.minute, clock.second);
        centre(canvas, PlotTop + 5, line, clock.confirmed ? Text : Muted, 4);
        std::snprintf(line, sizeof line, "%s %u %s 20%02u", Days[time.weekday - 1], time.day, Months[time.month - 1], time.year);
        centre(canvas, PlotTop + 38, line, Text);
        std::snprintf(line, sizeof line, "%s TIME%s%s", time.summer ? "SUMMER" : "WINTER",
                      time.change ? " - CLOCK CHANGES THIS HOUR" : "", time.leap ? " - LEAP SECOND" : "");
        centre(canvas, PlotTop + 49, line, time.change || time.leap ? Alert : Muted);
    } else {
        centre(canvas, PlotTop + 5, "--:--:--", Muted, 4);
        const char *state = "FINDING THE SECONDS";
        if (clock.minute) state = clock.rejected ? "BAD RECEPTION - TRYING THE NEXT MINUTE" : "READING THE TIME - READY AT SECOND 59";
        else if (clock.pulses) state = "WAITING FOR THE MINUTE MARK";
        centre(canvas, PlotTop + 38, state, clock.rejected ? Alert : Text);
        if (audible || clock.pulses) centre(canvas, PlotTop + 49, "THE FIRST TIME TAKES 1 TO 2 MINUTES", Muted);
        else centre(canvas, PlotTop + 49, "NO CARRIER YET - TURN OR MOVE THE ANTENNA", Alert);
    }
    // One cell per second: high for a 1, low for a 0.
    constexpr unsigned Cell = 5, Left = 12, Base = PlotTop + 78;
    for (unsigned i = 0; i < 59; ++i) {
        const unsigned x = Left + i * Cell;
        const bool now = clock.minute && i == clock.second;
        if (clock.bits[i] == Dcf77::Unknown) canvas.rect(x, Base - 2, Cell - 1, 2, now ? Cursor : Grid);
        else canvas.rect(x, Base - (clock.bits[i] ? 14 : 5), Cell - 1, clock.bits[i] ? 14 : 5, now ? Cursor : i < 15 ? Trace : Accent);
    }
    constexpr struct { unsigned from, to; const char *name; } Fields[] = {
        {1, 14, "WEATHER"}, {15, 20, "INFO"}, {21, 28, "MIN"}, {29, 35, "HOUR"}, {36, 58, "DATE"}};
    for (const auto &field : Fields) {
        const unsigned from = Left + field.from * Cell, width = (field.to - field.from + 1) * Cell - 1;
        canvas.rect(from, Base + 2, width, 1, Muted);
        canvas.text(from + (width - 6 * std::strlen(field.name)) / 2, Base + 5, field.name, Muted);
    }
    if (clock.minute) {
        std::snprintf(line, sizeof line, "SECOND %u: %s", clock.second, Dcf77::meaning(clock.second));
        centre(canvas, Base + 15, line, Text);
    }
}
}

void drawRadio(Canvas &canvas, const RadioTuner &tuner, const RadioSpectrum &spectrum, const RadioStatus &status) {
    char line[56];
    canvas.clear(Background);
    canvas.rect(0, 0, Canvas::Width, 24, Panel);
    canvas.text(8, 5, "RADIO", Text, 2);
    canvas.text(78, 9, tuner.band().name, Accent);
    right(canvas, 312, 9, status.battery, Muted);

    // With three decimals once the carrier is known, else what was dialled.
    const bool tuned = tuner.state() == RadioTuner::State::Tuned;
    const auto hertz = static_cast<unsigned long>(std::lround(status.hz)); // The target printf has no floats.
    if (tuned) std::snprintf(line, sizeof line, "%lu.%03lu", hertz / 1000, hertz % 1000);
    else std::snprintf(line, sizeof line, "%lu.%lu", hertz / 1000, hertz % 1000 / 100);
    canvas.text(8, 32, line, tuned && status.locked ? Text : Muted, 4);
    canvas.text(14 + 24 * std::strlen(line), 46, "KHZ", Muted, 2);

    const auto *service = radioService(float(status.hz));
    // Beside a known signal another carrier does not count.
    const float beside = !service ? 1000 : spectrum.binHz() < 100 ? 60 : 250;
    const auto *signal = spectrum.ready() ? spectrum.nearest(float(status.hz), beside) : nullptr;
    const char *state = "SCROLLING";
    uint16_t color = Muted;
    if (tuned) {
        state = status.locked ? "LOCKED" : service && !signal ? "LISTENING" : "FINE TUNING";
        color = status.locked ? Accent : Alert;
    } else if (tuner.state() == RadioTuner::State::Empty) {
        state = "NO SIGNAL HERE";
    }
    canvas.text(8, 68, state, color);
    if (tuned && service) canvas.text(100, 68, service->name, Text);
    if (signal) {
        std::snprintf(line, sizeof line, "%d DB OVER NOISE", int(signal->strength));
        right(canvas, 312, 68, line, Muted);
    }

    if (status.clock) timeSignal(canvas, *status.clock, signal);
    else plot(canvas, tuner, spectrum, status.hz);

    constexpr const char *Modes[] = {"AM", "AM NARROW", "TONE"};
    std::snprintf(line, sizeof line, "%s  %s %u%%", Modes[unsigned(status.mode)], status.sound ? "VOL" : "SOUND OFF", status.volume);
    if (!status.sound) std::snprintf(line, sizeof line, "%s  SOUND OFF", Modes[unsigned(status.mode)]);
    canvas.text(8, 196, line, status.sound ? Text : Alert);
    if (status.overload) std::snprintf(line, sizeof line, "INPUT TOO STRONG");
    else std::snprintf(line, sizeof line, "%uMV/DIV CPU %u%% GAPS %lu", status.millivolts, status.load,
                       static_cast<unsigned long>(status.gaps));
    right(canvas, 312, 196, line, status.overload || status.gaps ? Alert : Muted);

    canvas.rect(0, 210, Canvas::Width, 30, Panel);
    canvas.text(8, 215, "L/R SCROLL  UP/DOWN STATION  AUTO/HOLD VOLUME", Muted);
    if (*status.notice) canvas.text(8, 228, status.notice, Alert);
    else canvas.text(8, 228, "F1 BAND  F2 BACK  F3 SOUND  F4 AM/TONE", Muted);
}
}

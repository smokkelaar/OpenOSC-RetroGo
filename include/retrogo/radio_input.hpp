#pragma once
#include "retrogo/radio_receiver.hpp"

namespace retrogo {
// Gap-free CH1 capture at 4 MS/s through OpenOSC's analog front end and ADC
// clock. One circular DMA stream fills two blocks. The handler runs in its
// interrupt, so drawing and transforms in the foreground never cause a gap.
// ZT703S only; start() returns false elsewhere.
class RadioInput {
public:
    static constexpr unsigned RingBytes = 2 * RadioReceiver::Block;
    using Handler = void (*)(const int8_t *samples);
    // `ring` is 32-byte aligned, DMA-reachable and unused by anyone else.
    static bool start(int8_t *ring, unsigned range, Handler handler);
    static void stop();
    static bool range(unsigned index);  // Index into the scope's V/div ranges.
    static unsigned millivolts(unsigned index);
    static uint32_t gaps();             // Blocks lost since start().
    static unsigned load();             // CPU share of the interrupt, percent.
    static bool failed();               // The DMA stopped on a bus error.
    // The input rests here, clear of the ADC's unreliable 0xFF/0x00 transition.
    static constexpr int RestCode = 40;
};
}

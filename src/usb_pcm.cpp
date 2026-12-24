#include "retrogo/usb_pcm.hpp"
#include "retrogo/core.h"
#include "openosc/platform/critical_section.hpp"
#include <algorithm>
#include <atomic>

namespace retrogo {
namespace {
constexpr unsigned Capacity = 4096;
// 16,384 native samples for each 16,000 samples delivered to Windows.
constexpr unsigned InputStep = 128, Phases = 125;
static_assert(RG_AUDIO_RATE * Phases == 16000u * InputStep);
static_assert((Capacity & (Capacity - 1)) == 0 && UsbPcmCheckpointLead + RG_AUDIO_FRAME_CAPACITY <= Capacity);
static_assert(std::atomic<uint32_t>::is_always_lock_free);

int16_t ring[Capacity];
std::atomic<uint32_t> written{0}, consumed{0};
unsigned phase = 0;
bool primed = false;
}

unsigned usbPcmSubmit(const int16_t *samples, unsigned count) {
    const uint32_t head = written.load(std::memory_order_relaxed);
    const uint32_t tail = consumed.load(std::memory_order_acquire);
    count = std::min<uint32_t>(count, Capacity - (head - tail));
    for (unsigned i = 0; i < count; ++i)
        ring[(head + i) & (Capacity - 1)] = samples[i];
    written.store(head + count, std::memory_order_release);
    return count;
}

unsigned usbPcmQueued() {
    const uint32_t head = written.load(std::memory_order_relaxed);
    return head - consumed.load(std::memory_order_acquire);
}

bool usbPcmNeedsFrame(unsigned lead) { return usbPcmQueued() < lead; }

void usbAudioFill(int16_t *destination, uint16_t count) {
    uint32_t tail = consumed.load(std::memory_order_relaxed);
    const uint32_t head = written.load(std::memory_order_acquire);
    if (!primed && head - tail >= UsbPcmLead) primed = true;
    while (count && primed && head - tail >= 2) {
        const int32_t first = ring[tail & (Capacity - 1)];
        const int32_t second = ring[(tail + 1) & (Capacity - 1)];
        *destination++ = static_cast<int16_t>(first + (second - first) * int32_t(phase) / int32_t(Phases));
        --count;
        ++tail;
        phase += InputStep - Phases;
        if (phase >= Phases) {
            phase -= Phases;
            ++tail;
        }
    }
    if (count) {
        if (primed) tail = head;
        primed = false;
        phase = 0;
        std::fill_n(destination, count, int16_t{0});
    }
    consumed.store(tail, std::memory_order_release);
}

void usbPcmReset() {
    // On target this masks interrupts for only three state updates. Keep the
    // write cursor monotonic even if the host changes alternate setting mid-copy.
    const openosc::CriticalSection lock;
    consumed.store(written.load(std::memory_order_acquire), std::memory_order_release);
    primed = false;
    phase = 0;
}
}

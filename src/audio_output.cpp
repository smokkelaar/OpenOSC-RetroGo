#include "retrogo/audio_output.hpp"
#include <atomic>
#ifndef RETROGO_AUDIO_TEST
#include "openosc/platform/board.hpp"
#include "openosc/platform/critical_section.hpp"
#include "openosc/platform/interrupts.hpp"
#endif

namespace retrogo {
#if !defined(RETROGO_AUDIO_TEST) && OPENOSC_BOARD != 703
bool audioStart() { return false; }
void audioStop() {}
void audioQuiet() {}
bool audioRunning() { return false; }
unsigned audioSubmit(const int16_t *, unsigned) { return 0; }
unsigned audioQueued() { return 0; }
#else
namespace {
constexpr uint16_t Silence = 2048;
static_assert((AudioQueueCapacity & (AudioQueueCapacity - 1)) == 0);
static_assert(AudioPrebufferSamples < AudioQueueCapacity);
static_assert(std::atomic<uint32_t>::is_always_lock_free,
              "The audio interrupt must not call a locking atomic library");

// This ordinary BSS lives in DTCM, accessible to the CPU in both foreground and
// IRQ context. No DMA accesses it, so no DMA-visible SRAM or cache maintenance
// is needed. One foreground producer, one TIM6 consumer.
int16_t samples[AudioQueueCapacity];
std::atomic<uint32_t> written{0}, consumed{0}, running{0};
bool primed = false; // IRQ-owned while running; reset only with IRQ stopped.
uint32_t wholeTicks = 0, fractionalTicks = 0, timerCarry = 0;

bool configureClock(uint32_t hz) {
    const uint32_t whole = hz / AudioSampleRate;
    const uint32_t remainder = hz % AudioSampleRate;
    if (whole < 2 || whole > 65536 || (whole == 65536 && remainder)) return false;
    wholeTicks = whole;
    fractionalTicks = remainder;
    timerCarry = 0;
    return true;
}

uint32_t nextReload() {
    // Exactly timerHz timer ticks per AudioSampleRate periods. Adjacent periods
    // differ by at most one timer tick; no multiply, divide or loop in the IRQ.
    uint32_t ticks = wholeTicks;
    timerCarry += fractionalTicks;
    if (timerCarry >= AudioSampleRate) {
        timerCarry -= AudioSampleRate;
        ++ticks;
    }
    return ticks - 1;
}

void clearQueue() {
    written.store(0, std::memory_order_relaxed);
    consumed.store(0, std::memory_order_relaxed);
    primed = false;
}

uint16_t nextCode() {
    const uint32_t tail = consumed.load(std::memory_order_relaxed);
    const uint32_t head = written.load(std::memory_order_acquire);
    const uint32_t available = head - tail;
    if (!primed) {
        if (available < AudioPrebufferSamples) return Silence;
        primed = true;
    }
    if (!available) {
        primed = false;
        return Silence; // Never repeat the last sample after an underrun.
    }
    const int32_t sample = samples[tail & (AudioQueueCapacity - 1)];
    consumed.store(tail + 1, std::memory_order_release);
    // At most -256..255 codes about midscale: 1/8 of the DAC's full span.
    // The generator's physical output gain is not calibrated in OpenOSC.
    return uint16_t(int32_t(Silence) + sample / 128);
}

#if !defined(RETROGO_AUDIO_TEST) && OPENOSC_BOARD == 703
void floatJack() {
    GPIO_InitTypeDef gpio{};
    gpio.Pin = GPIO_PIN_6;
    gpio.Mode = GPIO_MODE_ANALOG;
    gpio.Pull = GPIO_NOPULL;
    HAL_GPIO_Init(GPIOA, &gpio);
}

void audioInterrupt() {
    if (!(TIM6->SR & TIM_SR_UIF)) return;
    TIM6->SR = 0;
    // ARPE means the value already queued was latched by this update. Schedule
    // the period after the one now running, never shorten a running interval.
    TIM6->ARR = nextReload();
    // TIM6 TRGO has already latched the previous DHR value at the exact sample
    // edge. Preload the following sample; no filesystem, allocation or waiting.
    DAC2->DHR12R1 = running.load(std::memory_order_relaxed) ? nextCode() : Silence;
}
#endif
}

bool audioRunning() { return running.load(std::memory_order_relaxed) != 0; }

unsigned audioQueued() {
    if (!audioRunning()) return 0;
    return written.load(std::memory_order_relaxed) - consumed.load(std::memory_order_acquire);
}

unsigned audioSubmit(const int16_t *input, unsigned count) {
    if (!audioRunning() || !input || !count) return 0;
    const uint32_t head = written.load(std::memory_order_relaxed);
    const uint32_t tail = consumed.load(std::memory_order_acquire);
    const unsigned room = AudioQueueCapacity - (head - tail);
    if (count > room) count = room;
    for (unsigned i = 0; i < count; ++i)
        samples[(head + i) & (AudioQueueCapacity - 1)] = input[i];
    written.store(head + count, std::memory_order_release);
    return count;
}

bool audioStart() {
    if (audioRunning()) return true;
#if defined(RETROGO_AUDIO_TEST)
    clearQueue();
    running.store(1, std::memory_order_relaxed);
    return true;
#elif OPENOSC_BOARD == 703
    if (!configureClock(openosc::TimerClock::apb1())) return false;
    __HAL_RCC_GPIOA_CLK_ENABLE();
    __HAL_RCC_TIM6_CLK_ENABLE();
    __HAL_RCC_TIM13_CLK_ENABLE();
    __HAL_RCC_DAC2_CLK_ENABLE();
    __HAL_RCC_BDMA2_CLK_ENABLE();
    // The game runtime has no scope/DMM generator owner. Still refuse to steal
    // a peripheral unexpectedly left active by another client.
    if ((TIM6->CR1 & TIM_CR1_CEN) || (TIM13->CR1 & TIM_CR1_CEN) ||
        (DAC2->CR & DAC_CR_EN1) || (BDMA2_Channel0->CCR & BDMA_CCR_EN)) return false;
    TIM6->CR1 = TIM_CR1_ARPE;
    TIM6->DIER = 0;
    TIM6->PSC = 0;
    TIM6->ARR = nextReload(); // T0: latched by the software update below.
    TIM6->CR2 = TIM_CR2_MMS_1;
    TIM6->EGR = TIM_EGR_UG;
    TIM6->SR = 0;
    TIM6->ARR = nextReload(); // T1: preloaded before the timer starts.
    floatJack();
    clearQueue();
    // Same physical DAC2_CH1 / PA6 and TIM6 trigger selection as OpenOSC's
    // generator/output.cpp; deliberately no BDMA requests or interrupts.
    DAC2->MCR = 0;
    DAC2->CR = 0;
    DAC2->DHR12R1 = Silence;
    DAC2->SR = DAC_SR_DMAUDR1;
    if (!openosc::Interrupts::attach(TIM6_DAC_IRQn, audioInterrupt, 6)) return false;
    DAC2->CR = DAC_CR_EN1 | DAC_CR_TEN1 | DAC_CR_TSEL1_0 | DAC_CR_TSEL1_2;
    running.store(1, std::memory_order_relaxed);
    __DMB();
    TIM6->DIER = TIM_DIER_UIE;
    TIM6->CR1 = TIM_CR1_ARPE | TIM_CR1_CEN;
    return true;
#else
    return false;
#endif
}

void audioQuiet() {
#ifndef RETROGO_AUDIO_TEST
    const openosc::CriticalSection lock;
#endif
    clearQueue();
}

void audioStop() {
#if !defined(RETROGO_AUDIO_TEST) && OPENOSC_BOARD == 703
    if (audioRunning()) {
        TIM6->DIER = 0;
        TIM6->CR1 = 0;
        openosc::Interrupts::detach(TIM6_DAC_IRQn);
        TIM6->SR = 0;
        DAC2->DHR12R1 = Silence;
        DAC2->CR = 0; // Output disabled, not an actively driven DC audio level.
        __DSB();
        floatJack();
    }
#endif
    running.store(0, std::memory_order_relaxed);
    clearQueue();
}

#ifdef RETROGO_AUDIO_TEST
uint16_t audioTestNextCode() { return audioRunning() ? nextCode() : Silence; }
bool audioTestClock(uint32_t timerHz) { return configureClock(timerHz); }
uint32_t audioTestNextReload() { return nextReload(); }
#endif
#endif // ZT703S hardware or host queue tests

bool audioStartTestTone() {
    if (audioQueued() || !audioStart()) return false;
    // Two short, gently ramped notes at 512 and 1024 Hz. Send through
    // the same queue and gain as game audio, independent of USB and ROMs.
    constexpr int16_t wave[] = {0, 1598, 3135, 4551, 5793, 6811, 7568, 8035,
                               8192, 8035, 7568, 6811, 5793, 4551, 3135, 1598};
    constexpr unsigned count = 3840;
    static_assert(count <= AudioQueueCapacity && count >= AudioPrebufferSamples);
    int16_t block[64];
    for (unsigned base = 0; base < count; base += 64) {
        for (unsigned i = 0; i < 64; ++i) {
            const unsigned pos = base + i;
            const unsigned t = pos % 2048;
            const unsigned phase = (pos < 2048 ? t : t * 2) % 32;
            const int amplitude = t < 128 ? int(t) : t < 1664 ? 128 :
                                  t < 1792 ? int(1792 - t) : 0;
            block[i] = int16_t((phase < 16 ? 1 : -1) * wave[phase % 16] * amplitude / 128);
        }
        if (audioSubmit(block, 64) != 64) {
            audioStop();
            return false;
        }
    }
    return true;
}
}

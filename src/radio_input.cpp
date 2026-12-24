#include "retrogo/radio_input.hpp"
#if OPENOSC_BOARD == 703
#include "openosc/acquisition/adc_clock.hpp"
#include "openosc/acquisition/frontend.hpp"
#include "openosc/calibration/record.hpp"
#include "openosc/platform/board.hpp"
#include "openosc/platform/dma_stream.hpp"
#include "openosc/platform/interrupts.hpp"
#include <new>
#endif

namespace retrogo {
#if OPENOSC_BOARD == 703
namespace {
using namespace openosc;
// DMA1 stream 1 on the TIM3 CH1 request: the first lane of OpenOSC's own
// scope capture, with the same byte transfers, FIFO and priority.
constexpr uint32_t Tim3Channel1Request = 23, FlagShift = 6;
constexpr uint32_t AllFlags = 0x3du << FlagShift, ErrorFlags = 0x0du << FlagShift;
constexpr uint32_t HalfFlag = 0x10u << FlagShift, FullFlag = 0x20u << FlagShift;
constexpr unsigned Block = RadioReceiver::Block;

CalibrationData factory;
calibration::ScopeCalibration calibrationView(factory);
scope::AnalogFrontend frontend(calibrationView);
// Built on first use and never destroyed: the runtime has no exit handlers.
alignas(scope::AdcClock) unsigned char clockMemory[sizeof(scope::AdcClock)];
scope::AdcClock *adcClock = nullptr;
int8_t *ringBuffer = nullptr;
RadioInput::Handler blockHandler = nullptr;
volatile uint32_t lost = 0, busy = 0;
volatile bool broken = false;

unsigned writing() { return DMA1_Stream1->NDTR > Block ? 0 : 1; }

void captureInterrupt() {
    const uint32_t began = DWT->CYCCNT;
    const uint32_t flags = DMA1->LISR & AllFlags;
    DMA1->LIFCR = flags;
    if (flags & ErrorFlags) {
        // A transfer or FIFO error may have lost samples. The stream only
        // stops for a transfer error; the foreground then starts again.
        lost = lost + 1;
        if (!(DMA1_Stream1->CR & DMA_SxCR_EN)) {
            broken = true;
            return;
        }
    }
    if (!(flags & (HalfFlag | FullFlag))) return;
    if ((flags & HalfFlag) && (flags & FullFlag)) lost = lost + 1;
    const unsigned done = writing() ^ 1;
    int8_t *samples = ringBuffer + done * Block;
    SCB_InvalidateDCache_by_Addr(reinterpret_cast<uint32_t *>(samples), Block);
    blockHandler(samples);
    if (writing() == done) lost = lost + 1; // Overwritten while in use.
    const uint32_t cycles = DWT->CYCCNT - began;
    busy = busy + (int32_t(cycles - busy) >> 4);
}

scope::FrontendSettings settings(unsigned range) {
    scope::FrontendSettings result;
    result.range[0] = range;
    // The factory transfer: code = (80 - position) / (0.625 * gain), gain 1.20.
    result.position[0] = 80 - RadioInput::RestCode * 3 / 4;
    result.coupling[0] = scope::Coupling::Ac;
    result.enabled[1] = false;
    return result;
}
}

bool RadioInput::start(int8_t *ring, unsigned range, Handler handler) {
    stop();
    const uint32_t clock = TimerClock::apb1();
    if (clock != TimerClock::apb2() || clock % RadioReceiver::SampleRate) return false;
    const uint16_t period = uint16_t(clock / RadioReceiver::SampleRate);
    if (period < 20) return false;
    // Without a factory record the front end uses the nominal offsets.
    if (!factory.valid()) CalibrationRecord().load(factory);
    ringBuffer = ring; // From here on stop() has something to undo.
    if (!frontend.scope(settings(range), 0)) return false;
    __HAL_RCC_DMA1_CLK_ENABLE();
    __HAL_RCC_GPIOD_CLK_ENABLE();
    __HAL_RCC_AHBSRAM1_CLK_ENABLE();
    __HAL_RCC_AHBSRAM2_CLK_ENABLE();
    __HAL_RCC_TIM3_CLK_ENABLE();
    GPIO_InitTypeDef gpio{};
    gpio.Pin = GPIO_PIN_All;
    gpio.Mode = GPIO_MODE_INPUT;
    gpio.Pull = GPIO_NOPULL;
    HAL_GPIO_Init(GPIOD, &gpio);
    if (!DmaStream::disable(DMA1_Stream1)) return false;

    blockHandler = handler;
    lost = busy = 0;
    broken = false;
    // No dirty line may be written back over the samples later.
    SCB_CleanInvalidateDCache_by_Addr(reinterpret_cast<uint32_t *>(ring), RingBytes);
    if (!adcClock) adcClock = new (clockMemory) scope::AdcClock;
    adcClock->start(0, period, clock);
    TIM3->CR1 = 0;
    TIM3->CR2 = 0;
    TIM3->SMCR = 0;
    TIM3->DIER = 0;
    TIM3->PSC = 0;
    TIM3->ARR = period - 1u;
    TIM3->CCR1 = period / 2;
    TIM3->CCMR1 = 0;
    TIM3->CCMR2 = 0;
    TIM3->CCER = 0;
    TIM3->EGR = TIM_EGR_UG;
    TIM3->CNT = 0;
    TIM3->SR = 0;
    DMAMUX1_Channel1->CCR = Tim3Channel1Request;
    DMA1->LIFCR = AllFlags;
    DMA1_Stream1->PAR = uint32_t(reinterpret_cast<uintptr_t>(&GPIOD->IDR)); // Low byte: CH1.
    DMA1_Stream1->M0AR = uint32_t(reinterpret_cast<uintptr_t>(ring));
    DMA1_Stream1->NDTR = RingBytes;
    DMA1_Stream1->FCR = DMA_SxFCR_FEIE | DMA_SxFCR_DMDIS | DMA_SxFCR_FTH_0;
    DMA1_Stream1->CR = (2u << 16) | DMA_SxCR_MSIZE_0 | DMA_SxCR_MINC | DMA_SxCR_CIRC | DMA_SxCR_MBURST_0 |
                       DMA_SxCR_HTIE | DMA_SxCR_TCIE | DMA_SxCR_TEIE | DMA_SxCR_DMEIE;
    // Below the generator's sample timer (6), USB (4) and the system tick (0).
    if (!Interrupts::attach(DMA1_Stream1_IRQn, captureInterrupt, 7)) return false;
    __DSB();
    DMA1_Stream1->CR |= DMA_SxCR_EN;
    TIM3->DIER = TIM_DIER_CC1DE;
    TIM3->SMCR = TIM_SMCR_SMS_1 | TIM_SMCR_SMS_2; // Start on the ADC clock.
    return true;
}

void RadioInput::stop() {
    if (!ringBuffer) return;
    // RM0455 15.3.19: the stream first, then its request.
    TIM3->SMCR = 0;
    TIM3->CR1 &= ~TIM_CR1_CEN;
    __DSB();
    Interrupts::detach(DMA1_Stream1_IRQn);
    DmaStream::disable(DMA1_Stream1);
    TIM3->DIER = 0;
    DMA1->LIFCR = AllFlags;
    if (adcClock) adcClock->stop();
    frontend.multimeterOff(); // Both inputs off, power held.
    ringBuffer = nullptr;
}

bool RadioInput::range(unsigned index) { return frontend.scope(settings(index), 0); }
unsigned RadioInput::millivolts(unsigned index) { return scope::VoltageRanges::millivolts(index); }
uint32_t RadioInput::gaps() { return lost; }
unsigned RadioInput::load() {
    const uint64_t blockCycles = uint64_t(SystemCoreClock) * Block / RadioReceiver::SampleRate;
    return unsigned(uint64_t(busy) * 100 / blockCycles);
}
bool RadioInput::failed() { return broken; }
#else
bool RadioInput::start(int8_t *, unsigned, Handler) { return false; }
void RadioInput::stop() {}
bool RadioInput::range(unsigned) { return false; }
unsigned RadioInput::millivolts(unsigned) { return 0; }
uint32_t RadioInput::gaps() { return 0; }
unsigned RadioInput::load() { return 0; }
bool RadioInput::failed() { return false; }
#endif
}

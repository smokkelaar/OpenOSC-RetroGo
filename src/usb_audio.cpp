#include "retrogo/usb_audio.hpp"
#include "retrogo/usb_audio_class.hpp"
#include "openosc/platform/board.hpp"
#include "openosc/platform/usb_core.hpp"
#include "openosc/usb/reattach_plan.hpp"
#include "openosc/usb/supply_ready.hpp"
#include "usbd_ctlreq.h"

// Shared OpenOSC PCD callbacks publish these when USB requests arrive.
namespace openosc {
volatile bool usbHostClaimed;
volatile uint32_t usbLastActivity;
}

namespace {
USBD_HandleTypeDef device;
PCD_HandleTypeDef pcd;
bool started;

// ST's STM32 USB AUDIO demo identity (0483:5730). These development images
// enumerate separately from OpenOSC's USBTMC/CDC and the Recovery disk.
// The PIO FIFO always reads whole words, including at the end of EP0 replies.
alignas(4) uint8_t deviceId[20] = {18,1, 0,2, 0,0,0,64, 0x83,0x04,0x30,0x57, 1,1,1,2,3,1};
alignas(4) uint8_t langId[] = {4,3,9,4};
alignas(4) uint8_t stringBuffer[64];
uint8_t *identity(USBD_SpeedTypeDef, uint16_t *length) { *length = deviceId[0]; return deviceId; }
uint8_t *language(USBD_SpeedTypeDef, uint16_t *length) { *length = sizeof langId; return langId; }
uint8_t *toString(const char *text, uint16_t *length) {
    USBD_GetString(reinterpret_cast<uint8_t*>(const_cast<char*>(text)), stringBuffer, length);
    return stringBuffer;
}
uint8_t *maker(USBD_SpeedTypeDef, uint16_t *length) { return toString("OpenOSC", length); }
uint8_t *product(USBD_SpeedTypeDef, uint16_t *length) { return toString("Zoyi RetroGo Audio", length); }
uint8_t *serial(USBD_SpeedTypeDef, uint16_t *length) {
    const auto *uid = reinterpret_cast<const uint32_t*>(UID_BASE);
    constexpr char hex[] = "0123456789ABCDEF";
    char text[25] = {};
    for (unsigned w = 0; w < 3; ++w)
        for (unsigned n = 0; n < 8; ++n)
            text[8*w + n] = hex[(uid[w] >> (28 - n*4)) & 15];
    return toString(text, length);
}
USBD_DescriptorsTypeDef descriptors = {identity, language, maker, product, serial, nullptr, nullptr};
}

extern "C" void HAL_PCD_MspInit(PCD_HandleTypeDef *) {
    // Display::initialize has already selected PLL3Q (48 MHz) as USB clock.
    __HAL_RCC_USB1_OTG_HS_CLK_ENABLE();
    GPIO_InitTypeDef gpio{};
    gpio.Pin = GPIO_PIN_11 | GPIO_PIN_12;
    gpio.Mode = GPIO_MODE_AF_PP;
    gpio.Speed = GPIO_SPEED_FREQ_VERY_HIGH;
    gpio.Alternate = GPIO_AF10_OTG1_HS;
    HAL_GPIO_Init(GPIOA, &gpio);
    HAL_NVIC_SetPriority(OTG_HS_IRQn, 4, 0);
    HAL_NVIC_ClearPendingIRQ(OTG_HS_IRQn);
    HAL_NVIC_EnableIRQ(OTG_HS_IRQn);
}

extern "C" USBD_StatusTypeDef USBD_LL_Init(USBD_HandleTypeDef *dev) {
    pcd = {};
    pcd.Instance = USB1_OTG_HS;
    pcd.Init.dev_endpoints = 2;  // EP0 control and EP1 isochronous capture
    pcd.Init.speed = PCD_SPEED_FULL;
    pcd.Init.phy_itface = PCD_PHY_EMBEDDED;
    pcd.Init.ep0_mps = EP_MPS_64;
    pcd.Init.Sof_enable = ENABLE;
    // Direct FIFO accesses let descriptors and PCM reside in ordinary DTCM.
    pcd.Init.dma_enable = DISABLE;
    pcd.Init.vbus_sensing_enable = DISABLE;
    pcd.pData = dev;
    dev->pData = &pcd;
    HAL_PWREx_EnableUSBVoltageDetector();
    if (!openosc::usb::supplyReady([] { return (PWR->CR3 & PWR_CR3_USB33RDY) != 0; }, HAL_GetTick, 10, 2000000))
        return USBD_FAIL;
    if (HAL_PCD_Init(&pcd) != HAL_OK ||
        HAL_PCDEx_SetRxFiFo(&pcd, 128) != HAL_OK ||
        HAL_PCDEx_SetTxFiFo(&pcd, 0, 64) != HAL_OK ||
        HAL_PCDEx_SetTxFiFo(&pcd, 1, 32) != HAL_OK) return USBD_FAIL;
    return USBD_OK;
}

namespace retrogo {
bool usbAudioStart() {
    if (started) return true;
    // Guarantee Windows sees a detach between the instrument and emulator,
    // including a quick off/on toggle in Settings.
    openosc::UsbCore::powerOff();
    openosc::Board::delay(openosc::usb::ReattachPlan::DetachMs);
    device = {};
    if (USBD_Init(&device, &descriptors, 0) != USBD_OK ||
        USBD_RegisterClass(&device, &uac::audioClass) != USBD_OK ||
        USBD_Start(&device) != USBD_OK) {
        HAL_NVIC_DisableIRQ(OTG_HS_IRQn);
        USBD_DeInit(&device);
        openosc::UsbCore::powerOff();
        return false;
    }
    started = true;
    return true;
}

void usbAudioStop() {
    if (!started) return;
    HAL_NVIC_DisableIRQ(OTG_HS_IRQn);
    USBD_DeInit(&device);
    openosc::UsbCore::powerOff();
    started = false;
}

bool usbAudioStreaming() { return uac::streaming(); }

bool usbAudioHostClockActive() {
    // The PCD records each EP1 IN completion. A host that selected the
    // streaming interface but stopped taking packets must not stop the game.
    const uint32_t last = openosc::usbLastActivity;
    return uac::streaming() && HAL_GetTick() - last < 8;
}

void usbAudioIrq() {
    const auto before = device.dev_state;
    HAL_PCD_IRQHandler(&pcd);
    if (before != device.dev_state) {
        if (device.dev_state == USBD_STATE_SUSPENDED) uac::suspend(&device);
        else if (before == USBD_STATE_SUSPENDED && device.dev_state == USBD_STATE_CONFIGURED)
            uac::resume(&device);
    }
}
}

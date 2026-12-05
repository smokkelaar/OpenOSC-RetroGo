#pragma once
#include "usbd_core.h"

namespace retrogo::uac {
constexpr unsigned Rate = 16000, SamplesPerPacket = Rate / 1000;
constexpr uint8_t Endpoint = 0x81;
extern USBD_ClassTypeDef audioClass;
bool streaming();
void suspend(USBD_HandleTypeDef *device);
void resume(USBD_HandleTypeDef *device);
}

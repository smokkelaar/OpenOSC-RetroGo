#include "retrogo/usb_audio_class.hpp"
#include "retrogo/usb_pcm.hpp"
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <vector>

namespace {
USBD_HandleTypeDef device{};
unsigned samples, packets, stalls, resets;
bool opened, failOpen, failTransfer;
std::vector<uint8_t> reply;
static void request(uint8_t type, uint8_t command, uint16_t value, uint16_t index, uint16_t length = 0) {
    uint8_t setup[] = {type, command, uint8_t(value), uint8_t(value >> 8), uint8_t(index),
                       uint8_t(index >> 8), uint8_t(length), uint8_t(length >> 8)};
    reply.clear();
    stalls = 0;
    USBD_LL_SetupStage(&device, setup);
}
void checkDescriptor() {
    request(0x80, USB_REQ_GET_DESCRIPTOR, 0x0200, 0, 9);
    assert(reply.size() == 9 && reply[4] == 2);
    const unsigned total = reply[2] | (unsigned(reply[3]) << 8);
    request(0x80, USB_REQ_GET_DESCRIPTOR, 0x0200, 0, total);
    assert(reply.size() == total && total == 100);
    unsigned interfaces = 0, terminals = 0, endpoints = 0, formats = 0, intf = 255, alt = 255;
    for (size_t pos = 0; pos < total;) {
        const auto *d = reply.data() + pos;
        assert(d[0] >= 2 && pos + d[0] <= total);
        if (d[1] == 4) {
            ++interfaces;
            intf = d[2]; alt = d[3];
            assert(d[5] == 1 && d[4] == ((intf == 1 && alt == 1) ? 1 : 0));
        } else if (d[1] == 0x24 && intf == 0) {
            if (d[2] == 1) assert(d[5] == 30 && d[7] == 1 && d[8] == 1);
            if (d[2] == 2) {
                ++terminals;
                assert(d[3] == 1 && d[4] == 3 && d[5] == 6 && d[7] == 1 && d[8] == 0 && d[9] == 0);
            }
            if (d[2] == 3) { ++terminals; assert(d[3] == 2 && d[4] == 1 && d[5] == 1 && d[7] == 1); }
        } else if (d[1] == 0x24 && intf == 1) {
            assert(alt == 1);
            if (d[2] == 1) assert(d[3] == 2 && d[5] == 1 && d[6] == 0);
            if (d[2] == 2) {
                ++formats;
                assert(d[3] == 1 && d[4] == 1 && d[5] == 2 && d[6] == 16 && d[7] == 1);
                assert((d[8] | d[9] << 8 | d[10] << 16) == 16000);
            }
        } else if (d[1] == 5) {
            ++endpoints;
            assert(intf == 1 && alt == 1 && d[2] == 0x81 && d[3] == 0x0d &&
                   d[4] == 32 && d[5] == 0 && d[6] == 1);
        }
        pos += d[0];
    }
    assert(interfaces == 3 && terminals == 2 && endpoints == 1 && formats == 1);
}
}

namespace retrogo {
void usbAudioFill(int16_t *dst, uint16_t count) {
    assert(count == 16);
    for (unsigned i = 0; i < count; ++i) dst[i] = int16_t(samples++);
}
void usbPcmReset() { ++resets; }
}

extern "C" {
USBD_StatusTypeDef USBD_LL_Init(USBD_HandleTypeDef*) { return USBD_OK; }
USBD_StatusTypeDef USBD_LL_DeInit(USBD_HandleTypeDef*) { return USBD_OK; }
USBD_StatusTypeDef USBD_LL_Start(USBD_HandleTypeDef*) { return USBD_OK; }
USBD_StatusTypeDef USBD_LL_Stop(USBD_HandleTypeDef*) { return USBD_OK; }
USBD_StatusTypeDef USBD_LL_OpenEP(USBD_HandleTypeDef*, uint8_t ep, uint8_t type, uint16_t size) {
    if (ep == 0x81) {
        assert(!opened && type == USBD_EP_TYPE_ISOC && size == 32);
        if (failOpen) return USBD_FAIL;
        opened = true;
    }
    return USBD_OK;
}
USBD_StatusTypeDef USBD_LL_CloseEP(USBD_HandleTypeDef*, uint8_t ep) {
    assert(ep == 0x81 && opened); opened = false; return USBD_OK;
}
USBD_StatusTypeDef USBD_LL_FlushEP(USBD_HandleTypeDef*, uint8_t) { return USBD_OK; }
USBD_StatusTypeDef USBD_LL_StallEP(USBD_HandleTypeDef*, uint8_t) { ++stalls; return USBD_OK; }
uint8_t USBD_LL_IsStallEP(USBD_HandleTypeDef*, uint8_t) { return 0; }
USBD_StatusTypeDef USBD_LL_ClearStallEP(USBD_HandleTypeDef*, uint8_t) { return USBD_OK; }
USBD_StatusTypeDef USBD_LL_SetUSBAddress(USBD_HandleTypeDef*, uint8_t) { return USBD_OK; }
uint32_t USBD_LL_GetRxDataSize(USBD_HandleTypeDef*, uint8_t) { return 0; }
USBD_StatusTypeDef USBD_LL_PrepareReceive(USBD_HandleTypeDef*, uint8_t, uint8_t*, uint32_t) { return USBD_OK; }
USBD_StatusTypeDef USBD_LL_Transmit(USBD_HandleTypeDef*, uint8_t ep, uint8_t *data, uint32_t size) {
    if (ep == 0x81) {
        assert(opened && size == 32);
        if (failTransfer) return USBD_FAIL;
        ++packets;
        for (unsigned n = 0; n < 16; ++n)
            assert((uint16_t(data[2*n]) | uint16_t(data[2*n+1]) << 8) == uint16_t(samples-16+n));
    } else if (size) {
        assert(ep == 0);
        reply.assign(data, data + size);
    }
    return USBD_OK;
}
}

int main() {
    using namespace retrogo::uac;
    USBD_Init(&device, nullptr, 0);
    USBD_RegisterClass(&device, &audioClass);
    USBD_LL_SetSpeed(&device, USBD_SPEED_FULL);
    USBD_LL_Reset(&device);
    checkDescriptor();
    request(0, USB_REQ_SET_ADDRESS, 7, 0);
    request(0, USB_REQ_SET_CONFIGURATION, 1, 0);
    assert(device.dev_state == USBD_STATE_CONFIGURED && !streaming() && !opened);
    request(0x81, USB_REQ_GET_INTERFACE, 0, 1, 1);
    assert(reply.size() == 1 && reply[0] == 0);
    request(0x01, USB_REQ_SET_INTERFACE, 1, 0);
    assert(stalls && !opened);
    request(0x01, USB_REQ_SET_INTERFACE, 2, 1);
    assert(stalls && !opened);
    failOpen = true;
    request(0x01, USB_REQ_SET_INTERFACE, 1, 1);
    assert(stalls && !opened && !streaming());
    failOpen = false;
    failTransfer = true;
    request(0x01, USB_REQ_SET_INTERFACE, 1, 1);
    assert(!stalls && opened && streaming() && packets == 0);
    failTransfer = false;
    USBD_LL_SOF(&device);
    assert(packets == 1);
    request(0x81, USB_REQ_GET_INTERFACE, 0, 1, 1);
    assert(reply.size() == 1 && reply[0] == 1);
    for (unsigned i = 0; i < 1000; ++i) {
        USBD_LL_SOF(&device);  // Cannot overwrite an in-flight packet.
        USBD_LL_DataInStage(&device, 1, nullptr);
    }
    assert(packets == 1001);
    USBD_LL_IsoINIncomplete(&device, 1);
    assert(packets == 1002);
    USBD_LL_Suspend(&device); suspend(&device);
    assert(!opened && !streaming());
    USBD_LL_SOF(&device); USBD_LL_Resume(&device); resume(&device);
    assert(opened && streaming() && packets == 1003);
    request(0x01, USB_REQ_SET_INTERFACE, 0, 1);
    assert(!opened && !streaming());
    USBD_LL_DataInStage(&device, 1, nullptr); USBD_LL_SOF(&device);
    assert(packets == 1003);
    request(0x01, USB_REQ_SET_INTERFACE, 1, 1);
    request(0x01, USB_REQ_SET_INTERFACE, 1, 1);
    USBD_LL_Reset(&device);
    assert(!opened && !streaming() && !device.ep_in[1].is_used);
    request(0, USB_REQ_SET_ADDRESS, 11, 0);
    request(0, USB_REQ_SET_CONFIGURATION, 1, 0);
    request(0x01, USB_REQ_SET_INTERFACE, 1, 1);
    USBD_LL_DevDisconnected(&device);
    assert(!streaming() && !opened && resets > 5);
    std::printf("UAC1 enumeration, capture, incomplete frames, restart and disconnect passed (%u packets).\n", packets);
}

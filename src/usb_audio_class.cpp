#include "retrogo/usb_audio_class.hpp"
#include "retrogo/usb_pcm.hpp"
#include "usbd_ctlreq.h"
#include "usbd_ioreq.h"

namespace retrogo::uac {
namespace {
constexpr uint8_t PacketBytes = SamplesPerPacket * sizeof(int16_t);
static_assert(Rate % 1000 == 0 && PacketBytes == 32);
// Audio 1.0, single fixed-rate PCM capture stream. The synchronous endpoint
// produces exactly 16 samples per full-speed USB frame. Windows groups the
// consecutive AudioControl and AudioStreaming interfaces into one function.
alignas(4) uint8_t configuration[] = {
    9, 2, 100,0, 2,1,0, 0xc0,50,          // Self-powered, configuration 1
    9, 4, 0,0,0, 1,1,0,0,                  // AC interface
    9, 0x24,1, 0,1, 30,0, 1,1,            // AC header, includes AS interface 1
    // Expose the game's mono mix as a line input. Windows hides UAC1's
    // embedded-synthesizer terminal by default (KSNODETYPE_SYNTHESIZER).
    12,0x24,2, 1, 0x03,0x06,0, 1,0,0,0,2, // Line connector, mono
    9, 0x24,3, 2, 1,1,0,1,0,               // USB streaming terminal fed by ID 1
    9, 4, 1,0,0, 1,2,0,0,                  // AS alternate 0, idle
    9, 4, 1,1,1, 1,2,0,0,                  // AS alternate 1, streaming
    7, 0x24,1, 2,1,1,0,                    // Link to terminal ID 2, PCM
    11,0x24,2, 1,1,2,16,1, (Rate & 255), (Rate >> 8), 0,
    9, 5, Endpoint,0x0d, PacketBytes,0, 1,0,0,
    7, 0x25,1, 0x80,0,0,0                  // Fixed-size packets, no rate control
};
static_assert(sizeof configuration == 100);
uint8_t *config(uint16_t *length) { *length = sizeof configuration; return configuration; }

alignas(4) int16_t packet[SamplesPerPacket];
alignas(4) uint8_t control[4];
bool alternate, pending;
volatile bool running;

uint8_t queuePacket(USBD_HandleTypeDef *device) {
    if (!running || pending) return USBD_OK;
    usbAudioFill(packet, SamplesPerPacket);
    pending = USBD_LL_Transmit(device, Endpoint, reinterpret_cast<uint8_t*>(packet), PacketBytes) == USBD_OK;
    return pending ? USBD_OK : USBD_FAIL;
}

bool openStream(USBD_HandleTypeDef *device) {
    if (USBD_LL_OpenEP(device, Endpoint, USBD_EP_TYPE_ISOC, PacketBytes) != USBD_OK) return false;
    device->ep_in[1].is_used = 1;
    device->ep_in[1].bInterval = 1;
    usbPcmReset();
    pending = false;
    running = true;
    queuePacket(device); // A transient transmit failure is retried at SOF.
    return true;
}

void closeStream(USBD_HandleTypeDef *device) {
    running = false;
    pending = false;
    if (device->ep_in[1].is_used) {
        USBD_LL_CloseEP(device, Endpoint);
        USBD_LL_FlushEP(device, Endpoint);
        device->ep_in[1].is_used = 0;
        device->ep_in[1].bInterval = 0;
    }
    usbPcmReset();
}

uint8_t reset(USBD_HandleTypeDef *device, uint8_t) {
    alternate = false;
    closeStream(device);
    return USBD_OK;
}

uint8_t setup(USBD_HandleTypeDef *device, USBD_SetupReqTypedef *r) {
    if (device->dev_state == USBD_STATE_CONFIGURED && r->wIndex <= 1) {
        if (r->bmRequest == 0x81 && !r->wValue) {
            if (r->bRequest == USB_REQ_GET_INTERFACE && r->wLength == 1) {
                control[0] = r->wIndex == 1 && alternate;
                return USBD_CtlSendData(device, control, 1);
            }
            if (r->bRequest == USB_REQ_GET_STATUS && r->wLength == 2) {
                control[0] = control[1] = 0;
                return USBD_CtlSendData(device, control, 2);
            }
        }
        if (r->bmRequest == 0x01 && r->bRequest == USB_REQ_SET_INTERFACE && !r->wLength &&
            (r->wValue == 0 || (r->wIndex == 1 && r->wValue == 1))) {
            if (r->wIndex == 1) {
                // SET_INTERFACE also resets an already selected alternate.
                closeStream(device);
                alternate = r->wValue == 1 && openStream(device);
                if (r->wValue && !alternate) { USBD_CtlError(device, r); return USBD_FAIL; }
            }
            return USBD_OK; // USBD_StdItfReq handles the status phase.
        }
    }
    USBD_CtlError(device, r);
    return USBD_FAIL;
}

// Both successful consumption and a missed frame release the old packet.
// The HAL flushes an incomplete ISO IN transfer before notifying the class.
uint8_t complete(USBD_HandleTypeDef *device, uint8_t ep) {
    if (ep != (Endpoint & 15)) return USBD_FAIL;
    pending = false;
    return queuePacket(device);
}
}

bool streaming() { return running; }
void suspend(USBD_HandleTypeDef *device) { if (alternate) closeStream(device); }
void resume(USBD_HandleTypeDef *device) { if (alternate && !running) openStream(device); }

USBD_ClassTypeDef audioClass = {reset, reset, setup, nullptr, nullptr, complete, nullptr, queuePacket,
                                complete, nullptr, nullptr, config, nullptr, nullptr};
}

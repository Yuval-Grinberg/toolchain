/*
 * T-stale: usb_Init after the OS has used the USB link (here: a dusb file
 * transfer, as after sending a program with TI Connect). Audit item B9.
 *
 * The OS leaves FIFO interrupt status behind. usb_Init unmasks every RX FIFO
 * interrupt without clearing it, and _ExecuteDma then looks up an endpoint of
 * a root device that does not exist, following garbage pointers.
 *
 * Mode 1 makes such status for real (device role): the host sends a bulk
 * OUT packet that no transfer takes, so it stays in endpoint 2's FIFO with
 * its OUT status set; then the host goes away and the library is restarted,
 * with the packet still there and no root device.
 */
#include <string.h>

#include "usbtest.h"
#include "test_device.h"

static unsigned fifo_events;
static volatile bool configured;
static uint8_t received[64];
static volatile bool received_done;
static volatile size_t received_length;

static usb_error_t received_handler(usb_endpoint_t endpoint, usb_transfer_status_t status,
                                    size_t transferred, usb_transfer_data_t *data) {
    (void)endpoint;
    (void)data;
    received_length = status == USB_TRANSFER_COMPLETED ? transferred : 0;
    received_done = true;
    return USB_SUCCESS;
}

static usb_error_t handler(usb_event_t event, void *event_data, usb_callback_data_t *data) {
    (void)event_data;
    (void)data;
    if (event >= USB_FIFO0_SHORT_PACKET_INTERRUPT && event <= USB_FIFO3_SHORT_PACKET_INTERRUPT) {
        fifo_events++;
    } else if (event == USB_HOST_CONFIGURE_EVENT) {
        configured = true;
    }
    return USB_SUCCESS;
}

/* usb_HandleEvents for ms milliseconds; the first error, if any. */
static usb_error_t events_for(unsigned ms) {
    uint32_t start = usb_GetCycleCounter();
    usb_error_t error = USB_SUCCESS;
    while (error == USB_SUCCESS && usbtest_ms_since(start) < ms) {
        error = usb_HandleEvents();
    }
    return error;
}

/* Endpoint 2 OUT's FIFO, as the library mapped it (endpoint map 0xE201A1,
 * high nibble: FIFO 1 with more than two endpoints, FIFO 2 when the
 * configuration has two and gets two-block FIFOs): its byte count
 * and its OUT interrupt status. */
#define EP2_OUT_FIFO() (*(volatile uint8_t *)0xE201A1 >> 4 & 3)
#define FIFO1_BYTES() (*(volatile uint16_t *)(0xE201B0 + 4 * EP2_OUT_FIFO()) & 0x7FF)
#define FIFO1_OUT_STATUS() (*(volatile uint8_t *)0xE20148 & 1 << 2 * EP2_OUT_FIFO())

/* Waits up to 300 ms, handling no events, for a packet in that FIFO. */
static void wait_for_packet(void) {
    uint32_t start = usb_GetCycleCounter();
    while (usbtest_ms_since(start) < 300 && !(FIFO1_BYTES() && FIFO1_OUT_STATUS())) {
    }
}

static int left_in_fifo(void) {
    usb_error_t error = usb_Init(handler, NULL, &standard, USB_DEFAULT_INIT_FLAGS);
    CHECK("stale.dev_init", error == USB_SUCCESS, "usb_Init -> %d", error);
    REQUEST("plug");
    usbtest_wait(&configured, 5000);
    CHECK("stale.dev_configured", configured, "no HOST_CONFIGURE event");
    /* The host sends its packet now, while no events are handled: the
     * packet and its status stay, as the OS link leaves them. */
    wait_for_packet();
    CHECK("stale.dev_packet_left", FIFO1_BYTES() == 64 && FIFO1_OUT_STATUS(),
          "FIFO %u: %u bytes, OUT status %u", EP2_OUT_FIFO(), FIFO1_BYTES(), FIFO1_OUT_STATUS() != 0);
    REQUEST("unplug");
    usb_Cleanup();
    /* The library starts with the packet and its status left over and no
     * root device: B9's state. */
    fifo_events = 0;
    error = usb_Init(handler, NULL, &standard, USB_DEFAULT_INIT_FLAGS);
    /* The status is what reaches _ExecuteDma.  The packet itself goes with
     * the FIFO reset on hardware; CEmu does not model that reset (its OS
     * link backend depends on it being ignored), so the bytes are noted. */
    CHECK("stale.dev_init_clears_status", error == USB_SUCCESS && !FIFO1_OUT_STATUS(),
          "usb_Init -> %d; FIFO 1 OUT status %u", error, FIFO1_OUT_STATUS() != 0);
    NOTE("after usb_Init: FIFO 1 holds %u bytes", FIFO1_BYTES());
    error = events_for(300);
    CHECK("stale.dev_events_after_reinit", error == USB_SUCCESS && fifo_events == 0,
          "usb_HandleEvents -> %d, %u FIFO events", error, fifo_events);
    /* A new host sends 16 bytes of 0xA5: the first transfer must get them,
     * not the 64 bytes left over. */
    configured = false;
    REQUEST_ARG("plug", "%s", "fresh");
    usbtest_wait(&configured, 5000);
    if (configured) {
        usb_device_t host = usb_FindDevice(NULL, NULL, USB_SKIP_HUBS);
        usb_endpoint_t out = usb_GetDeviceEndpoint(host, USB_HOST_TO_DEVICE | 2);
        memset(received, 0, sizeof(received));
        received_done = false;
        if (usb_ScheduleBulkTransfer(out, received, sizeof(received), received_handler,
                                     NULL) == USB_SUCCESS) {
            usbtest_wait(&received_done, 3000);
        }
    }
    {
        bool fresh = received_length == 16;
        for (unsigned i = 0; fresh && i < 16; i++) {
            fresh = received[i] == 0xA5;
        }
        CHECK("stale.dev_first_transfer_gets_new_data", configured && received_done && fresh,
              "configured %u, done %u, %u bytes, first %02X %02X", configured, received_done,
              (unsigned)received_length, received[0], received[1]);
    }
    /* The unplug race: the host sends a packet and goes away before any
     * event is handled, so its OUT status is handled with no root device. */
    wait_for_packet();
    {
        bool left = FIFO1_BYTES() == 64 && FIFO1_OUT_STATUS();
        REQUEST("unplug");
        error = events_for(300);
        CHECK("stale.dev_unplug_race", left && error == USB_SUCCESS,
              "packet left %u; usb_HandleEvents -> %d", left, error);
        NOTE("after the unplug race: FIFO 1 %u bytes, OUT status %u", FIFO1_BYTES(),
             FIFO1_OUT_STATUS() != 0);
    }
    PASS("stale.survived");
    usb_Cleanup();
    DONE();
    return 0;
}

int main(void) {
    NOTE("start");
    if (usbtest_param("mode", 0) == 1) {
        return left_in_fifo();
    }
    usb_Init(handler, NULL, NULL, USB_DEFAULT_INIT_FLAGS);
    usbtest_pump(500);
    CHECK("stale.no_fifo_events_unplugged", fifo_events == 0,
          "%u FIFO interrupt events with nothing attached", fifo_events);
    PASS("stale.survived");
    usb_Cleanup();
    DONE();
    return 0;
}

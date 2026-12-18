/*
 * T-event: the event-callback return contract. Audit items D7 and D24.
 * Header: "Return USB_SUCCESS to initialize the device, USB_IGNORE to ignore
 * it without erroring" (USB_DEVICE_CONNECTED_EVENT).
 */
#include "usbtest.h"

static volatile bool connected;
static unsigned debug_events;

static usb_error_t handler(usb_event_t event, void *event_data, usb_callback_data_t *data) {
    (void)event_data;
    (void)data;
    if (event >= USB_DEVICE_INTERRUPT) {
        debug_events++;
    }
    if (event == USB_DEVICE_CONNECTED_EVENT) {
        connected = true;
        return USB_IGNORE;
    }
    return USB_SUCCESS;
}

int main(void) {
    NOTE("start");
    usb_error_t error = USB_SUCCESS, first_error = USB_SUCCESS;
    uint32_t start;

    usb_Init(handler, NULL, NULL, USB_DEFAULT_INIT_FLAGS);
    REQUEST("plug");
    start = usb_GetCycleCounter();
    while (!connected && usbtest_ms_since(start) < 2000) {
        error = usb_HandleEvents();
        if (error != USB_SUCCESS && first_error == USB_SUCCESS) {
            first_error = error;
        }
    }
    CHECK("event.connected_seen", connected, "no CONNECTED event");
    CHECK("event.ignore_is_not_an_error", first_error == USB_SUCCESS,
          "usb_HandleEvents returned %d after the callback returned USB_IGNORE", first_error);
    /* Debug events are delivered in normal builds (callbacks must tolerate them). */
    usbtest_pump(50);
    NOTE("debug events seen: %u", debug_events);
    CHECK("event.debug_events_delivered", debug_events > 0, "no debug events");
    usb_Cleanup();
    DONE();
    return 0;
}

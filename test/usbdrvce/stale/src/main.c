/*
 * T-stale: usb_Init after the OS has used the USB link (here: a dusb file
 * transfer, as after sending a program with TI Connect). Audit item B9.
 *
 * The OS leaves FIFO interrupt status behind. usb_Init unmasks every RX FIFO
 * interrupt without clearing it, and _ExecuteDma then looks up an endpoint of
 * a root device that does not exist, following garbage pointers.
 */
#include "usbtest.h"

static unsigned fifo_events;

static usb_error_t handler(usb_event_t event, void *event_data, usb_callback_data_t *data) {
    (void)event_data;
    (void)data;
    if (event >= USB_FIFO0_SHORT_PACKET_INTERRUPT && event <= USB_FIFO3_SHORT_PACKET_INTERRUPT) {
        fifo_events++;
    }
    return USB_SUCCESS;
}

int main(void) {
    NOTE("start");
    usb_Init(handler, NULL, NULL, USB_DEFAULT_INIT_FLAGS);
    usbtest_pump(500);
    CHECK("stale.no_fifo_events_unplugged", fifo_events == 0,
          "%u FIFO interrupt events with nothing attached", fifo_events);
    PASS("stale.survived");
    usb_Cleanup();
    DONE();
    return 0;
}

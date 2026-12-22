/*
 * hsprobe (investigation step 0, R6): can the calculator's USB port run at
 * high speed?  usbdrvce forces full speed in usb_Init (device control
 * register 0xE20100, bit 9: "Forced to be Full-Speed Mode" in Faraday's
 * U-Boot driver, bUsbDevForceFullSpd in ti84pce.inc).  Bit 6 reads the
 * negotiated speed (1 = high speed; Linux DMCR_HS_EN, U-Boot DEVCTRL_HS).
 *
 * Reads only, except with param hs=1: then bit 9 is cleared right after
 * usb_Init, before the plug (the host's reset and the controller's chirp
 * come after the plug), and restored before usb_Cleanup.  The descriptors
 * stay the full-speed ones of test_device.h (bulk max packet 64): enough for
 * the host to report the speed it negotiated; a high-speed run would need
 * 512-byte bulk endpoints (USB 2.0 5.8.3).
 *
 * NOTEs: the register as the OS left it, after usb_Init, and after
 * configuration.  The PC reads the speed from sysfs while the program holds
 * the link for hold_ms.
 */
#include "usbtest.h"

#include "test_device.h"

#define DEVCTRL ((volatile uint8_t *)0xE20100)

static volatile bool configured;
static volatile uint8_t setups;

static usb_error_t handler(usb_event_t event, void *event_data, usb_callback_data_t *data) {
    (void)event_data; (void)data;
    USBTEST_EVENT(event);
    if (event == USB_DEFAULT_SETUP_EVENT) {
        setups++;
    } else if (event == USB_HOST_CONFIGURE_EVENT) {
        configured = true;
    }
    return USB_SUCCESS;
}

static void note_devctrl(const char *when) {
    uint8_t lo = DEVCTRL[0], hi = DEVCTRL[1];
    NOTE("hsprobe devctrl %s: %02X %02X (force full speed %u, high speed %u)", when, lo, hi,
         (hi >> 1) & 1, (lo >> 6) & 1);
}

int main(void) {
    usb_error_t error;
    unsigned hs = usbtest_param("hs", 0);
    unsigned hold_ms = usbtest_param("hold_ms", 100);

    NOTE("start hs=%u", hs);
    note_devctrl("as the OS left it");
    error = usb_Init(handler, NULL, &standard, USB_DEFAULT_INIT_FLAGS);
    CHECK("hsprobe.init", error == USB_SUCCESS, "usb_Init -> %d", error);
    note_devctrl("after usb_Init");
    if (hs) {
        DEVCTRL[1] &= (uint8_t)~0x02;
        note_devctrl("force full speed cleared");
    }
    REQUEST("plug");
    usbtest_wait(&configured, 5000);
    CHECK("hsprobe.configured", configured, "no HOST_CONFIGURE event (%u setups)", setups);
    note_devctrl("configured");
    usbtest_pump(hold_ms);
    note_devctrl("after hold");
    DEVCTRL[1] |= 0x02;
    usb_Cleanup();
    DONE();
    return 0;
}

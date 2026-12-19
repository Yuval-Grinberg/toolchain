/*
 * T-replug: a device unplugged and plugged in again while the application is
 * busy, so that usb_HandleEvents sees the disconnect and the new connect only
 * afterwards, together. Found with the hardware-mode harness, where the
 * program waits at a prompt during a replug.
 *   replug.busy_enabled  the device was enabled before the replug
 *   replug.busy_disabled the device was disabled (usb_DisableDevice) first
 *   replug.busy_adapter  on hardware, the OTG adapter is pulled out too
 * Expected each time: DISCONNECTED for the old device, then CONNECTED and
 * ENABLED for the new one (the handler resets it on CONNECTED), and the new
 * device answers a request.
 *
 * B19: the unplug also raises an OTG plug-removed interrupt, handled after
 * the port change in the same usb_HandleEvents pass. It disconnected the
 * root child, by then the new device: events XCX, or CX after
 * usb_DisableDevice, and no device.
 */
#include "usbtest.h"

#include <string.h>

static usb_device_t device;
static volatile bool enabled, disabled;
static char order[16];
static uint8_t order_len;
/* Events of interrupts that usb_Init leaves masked or not enabled (device
 * Idle, OTG B session end): CEmu raises B session end on every replug. */
static unsigned masked_events;
static uint8_t portsc[16]; /* PORTSC bits 0-3 (CCS CSC PE PEC) at each event */

#define PORTSC (*(volatile uint8_t *)0xE20030)

static usb_error_t handler(usb_event_t event, void *event_data, usb_callback_data_t *data) {
    (void)data;
    char c = 0;
    switch (event) {
        case USB_DEVICE_CONNECTED_EVENT:
            c = 'C';
            device = event_data;
            usb_ResetDevice(device);
            break;
        case USB_DEVICE_ENABLED_EVENT:
            c = 'E';
            enabled = true;
            device = event_data;
            break;
        case USB_DEVICE_DISABLED_EVENT:
            c = 'D';
            disabled = true;
            break;
        case USB_DEVICE_DISCONNECTED_EVENT:
            c = 'X';
            device = NULL;
            break;
        case USB_DEVICE_IDLE_INTERRUPT:
        case USB_B_SESSION_END_INTERRUPT:
            masked_events++;
            break;
        default:
            break;
    }
    if (c && order_len < sizeof(order) - 1) {
        portsc[order_len] = PORTSC & 0x0F;
        order[order_len++] = c;
        order[order_len] = '\0';
    }
    return USB_SUCCESS;
}

/* The controller's view of the replug before the library handles it: which
 * interrupts did it raise? (On hardware: is plug-removed raised when only
 * the device is unplugged, or only with the OTG adapter?) */
static void raw_state(const char *id) {
    NOTE("%s: raw PORTSC %08lx USBSTS %08lx OTGISR %08lx OTGCSR %08lx ISR %02x", id,
         *(volatile uint32_t *)0xE20030, *(volatile uint32_t *)0xE20014,
         *(volatile uint32_t *)0xE20084, *(volatile uint32_t *)0xE20080,
         *(volatile uint8_t *)0xE200C0);
}

/* what: the REQ text, which the hardware prompt shows. */
static void busy_replug(const char *id, const char *answer_id, const char *what) {
    order_len = 0;
    order[0] = '\0';
    enabled = false;
    REQUEST_BUSY(what);
    raw_state(id);
    usbtest_spin_cycles(300 * 48000UL); /* busy: no usb_HandleEvents */
    usbtest_wait(&enabled, 2000);
    NOTE("%s: events %s", id, order);
    if (enabled && device) {
        usb_device_descriptor_t desc;
        size_t length = 0;
        usb_error_t error = usb_GetDeviceDescriptor(device, &desc, sizeof(desc), &length);
        if (error == USB_SUCCESS) {
            NOTE("%s: device %04x:%04x", id, desc.idVendor, desc.idProduct);
        }
        CHECK(answer_id, error == USB_SUCCESS && length == sizeof(desc),
              "GET_DESCRIPTOR -> %d, %u bytes", error, (unsigned)length);
    } else {
        FAIL(answer_id, "no enabled device");
    }
    for (uint8_t i = 0; i < order_len; i++) {
        NOTE("%s: %c with PORTSC %c%c%c%c (CCS CSC PE PEC)", id, order[i],
             portsc[i] & 1 ? '1' : '0', portsc[i] & 2 ? '1' : '0', portsc[i] & 4 ? '1' : '0',
             portsc[i] & 8 ? '1' : '0');
    }
    CHECK(id, enabled && device && !strcmp(order, "XCE"),
          "events \"%s\", expected \"XCE\" (X disconnected, C connected, E enabled, "
          "D disabled)", order);
}

int main(void) {
    NOTE("start");
    usbtest_stopwatch_start();
    usb_Init(handler, NULL, NULL, USB_DEFAULT_INIT_FLAGS);
    REQUEST("plug");
    usbtest_wait(&enabled, 3000);
    {
        /* The test is about the host role: a device behind an OTG adapter
         * whose ID pin is grounded. Plugged into a computer, or through an
         * adapter that leaves ID open, the calculator is a device (role 30)
         * and a host's bus resets give the same events (first hardware
         * run). */
        usb_role_t role = usb_GetRole();
        NOTE("role %02X (00 = host with an A plug)", role);
        CHECK("replug.host_role", !(role & (USB_ROLE_DEVICE | USB_ROLE_B)),
              "role %02X: the calculator is a USB device; plug a USB device in "
              "through an OTG adapter (ID grounded), not a computer", role);
    }
    CHECK("replug.enabled", enabled && device, "no ENABLED event");

    busy_replug("replug.busy_enabled", "replug.busy_enabled_answers",
                "replug device: unplug the device, plug it back");

    if (device) {
        disabled = false;
        usb_DisableDevice(device);
        usbtest_wait(&disabled, 500);
    }
    busy_replug("replug.busy_disabled", "replug.busy_disabled_answers",
                "replug device: unplug the device, plug it back");

    /* The same with the OTG adapter pulled out of the calculator too (on
     * hardware this also changes the ID pin; CEmu replugs the same way). */
    busy_replug("replug.busy_adapter", "replug.busy_adapter_answers",
                "replug adapter: pull the adapter, plug it back");

    CHECK("replug.no_masked_events", masked_events == 0,
          "%u events of masked interrupts (Idle, B session end)", masked_events);
    usb_Cleanup();
    DONE();
    return 0;
}

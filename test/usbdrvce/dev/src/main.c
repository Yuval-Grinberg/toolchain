/*
 * T-dev: the calculator in the device role, driven by a scripted host.
 * Audit items D13 (SetEndpointHalt cancels pending transfers), D22
 * (GetEndpointMaxPacketSize(NULL)) and D23 (standard requests handled by the
 * library). The host side reports its own results; see scenarios.py.
 *
 * Protocol with the host script (in order):
 *   vendor IN  0xC0/0x02 len 4  -> "PONG" (answered here)
 *   vendor OUT 0x40/0x01 len 4  -> data stored and checked here
 *   bulk OUT ep 2 then IN ep 1  -> echoed, ECHOES times
 * Scenario dev-halt (param halt=1) instead, right after configuration:
 *   OUT ep 2 halted with a pending receive, host clears the halt
 *   bulk OUT ep 2 then IN ep 1  -> one more echo
 */
#include "usbtest.h"

#include <string.h>

#define ECHOES 3

size_t max_packet_size_null_dirty_hl(void);  /* dirty.s */

static const usb_string_descriptor_t langids = {
    .bLength = 4,
    .bDescriptorType = USB_STRING_DESCRIPTOR,
    .bString = { 0x0409 },
};
static const usb_string_descriptor_t product = {
    .bLength = sizeof(L"usbdrvce test"),
    .bDescriptorType = USB_STRING_DESCRIPTOR,
    .bString = L"usbdrvce test",
};
static const usb_string_descriptor_t *const strings[] = { &product };

static struct {
    usb_configuration_descriptor_t configuration;
    usb_interface_descriptor_t interface;
    usb_endpoint_descriptor_t endpoints[2];
} configuration1 = {
    .configuration = {
        .bLength = sizeof(usb_configuration_descriptor_t),
        .bDescriptorType = USB_CONFIGURATION_DESCRIPTOR,
        .wTotalLength = sizeof(configuration1),
        .bNumInterfaces = 1,
        .bConfigurationValue = 1,
        .bmAttributes = USB_BUS_POWERED | USB_NO_REMOTE_WAKEUP,
        .bMaxPower = 100 / 2,
    },
    .interface = {
        .bLength = sizeof(usb_interface_descriptor_t),
        .bDescriptorType = USB_INTERFACE_DESCRIPTOR,
        .bInterfaceNumber = 0,
        .bNumEndpoints = 2,
        .bInterfaceClass = USB_VENDOR_SPECIFIC_CLASS,
    },
    .endpoints = {
        {
            .bLength = sizeof(usb_endpoint_descriptor_t),
            .bDescriptorType = USB_ENDPOINT_DESCRIPTOR,
            .bEndpointAddress = USB_HOST_TO_DEVICE | 2,
            .bmAttributes = USB_BULK_TRANSFER,
            .wMaxPacketSize = 64,
        },
        {
            .bLength = sizeof(usb_endpoint_descriptor_t),
            .bDescriptorType = USB_ENDPOINT_DESCRIPTOR,
            .bEndpointAddress = USB_DEVICE_TO_HOST | 1,
            .bmAttributes = USB_BULK_TRANSFER,
            .wMaxPacketSize = 64,
        },
    },
};
static const usb_configuration_descriptor_t *const configurations[] = {
    &configuration1.configuration,
};
static usb_device_descriptor_t device_descriptor = {
    .bLength = sizeof(usb_device_descriptor_t),
    .bDescriptorType = USB_DEVICE_DESCRIPTOR,
    .bcdUSB = 0x0200,
    .bMaxPacketSize0 = 64,
    .idVendor = 0x1234,
    .idProduct = 0xDE0C,
    .bcdDevice = 0x0100,
    .iProduct = 1,
    .bNumConfigurations = 1,
};
static const usb_standard_descriptors_t standard = {
    .device = &device_descriptor,
    .configurations = configurations,
    .langids = &langids,
    .numStrings = 1,
    .strings = strings,
};

static volatile bool configured, vendor_out_done;
static volatile uint8_t setups;
static uint8_t vendor_in[4] = { 'P', 'O', 'N', 'G' };
static uint8_t vendor_out[4];
static volatile usb_transfer_status_t pending_status;
static size_t pending_length;
static volatile bool pending_done;

static usb_error_t vendor_out_handler(usb_endpoint_t endpoint, usb_transfer_status_t status,
                                      size_t transferred, usb_transfer_data_t *data) {
    (void)endpoint; (void)data;
    vendor_out_done = status == USB_TRANSFER_COMPLETED && transferred == sizeof(vendor_out);
    return USB_SUCCESS;
}

static usb_error_t handler(usb_event_t event, void *event_data, usb_callback_data_t *data) {
    (void)data;
    switch (event) {
        case USB_DEFAULT_SETUP_EVENT: {
            const usb_control_setup_t *setup = event_data;
            usb_device_t host = usb_FindDevice(NULL, NULL, USB_SKIP_HUBS);
            setups++;
            if (setup->bmRequestType == (USB_DEVICE_TO_HOST | USB_VENDOR_REQUEST) &&
                setup->bRequest == 0x02 && setup->wLength == sizeof(vendor_in)) {
                usb_ScheduleDefaultControlTransfer(host, setup, vendor_in, NULL, NULL);
                return USB_IGNORE;
            }
            if (setup->bmRequestType == (USB_HOST_TO_DEVICE | USB_VENDOR_REQUEST) &&
                setup->bRequest == 0x01 && setup->wLength == sizeof(vendor_out)) {
                usb_ScheduleDefaultControlTransfer(host, setup, vendor_out,
                                                   vendor_out_handler, NULL);
                return USB_IGNORE;
            }
            break;
        }
        case USB_HOST_CONFIGURE_EVENT:
            configured = true;
            break;
        default:
            break;
    }
    return USB_SUCCESS;
}

static usb_error_t pending_handler(usb_endpoint_t endpoint, usb_transfer_status_t status,
                                   size_t transferred, usb_transfer_data_t *data) {
    (void)endpoint; (void)data;
    pending_status = status;
    pending_length = transferred;
    pending_done = true;
    return USB_SUCCESS;
}

static bool echo(usb_endpoint_t out, usb_endpoint_t in, unsigned index) {
    static uint8_t buffer[64];
    size_t received = 0, sent = 0;
    usb_error_t error = usb_BulkTransfer(out, buffer, sizeof(buffer), 0, &received);
    if (error != USB_SUCCESS) {
        NOTE("echo %u: receive -> %d", index, error);
        return false;
    }
    error = usb_BulkTransfer(in, buffer, received, 0, &sent);
    if (error != USB_SUCCESS || sent != received) {
        NOTE("echo %u: send %u of %u -> %d", index, (unsigned)sent, (unsigned)received, error);
        return false;
    }
    return true;
}

/* Scenario dev-halt. D13: halting an endpoint cancels its pending
 * transfers; then the host clears the halt with CLEAR_FEATURE and echoes
 * once more. */
static uint8_t pending_buffer[64];

static void halt_and_clear(usb_endpoint_t out, usb_endpoint_t in) {
    usb_error_t error;

    /* A receive on
     * the OUT endpoint stays pending until the host sends (an IN transfer
     * would already be in the FIFO). */
    pending_done = false;
    error = usb_ScheduleBulkTransfer(out, pending_buffer, sizeof(pending_buffer),
                                     pending_handler, NULL);
    if (error == USB_SUCCESS) {
        error = usb_SetEndpointHalt(out);
    }
    usbtest_wait(&pending_done, 200);
    CHECK("dev.halt_cancels_pending",
          error == USB_SUCCESS && pending_done &&
          (pending_status & (USB_TRANSFER_CANCELLED | USB_TRANSFER_STALLED)),
          "-> %d, done %d, status %02X", error, pending_done, pending_status);
    REQUEST("sync-halted");

    /* The host clears the halt with CLEAR_FEATURE, then echoes once more. If
     * the halt left the receive queued (D13), that receive gets the data. */
    if (!pending_done) {
        size_t sent = 0;
        usbtest_wait(&pending_done, 2000);
        error = pending_done ? usb_BulkTransfer(in, pending_buffer, pending_length, 0, &sent)
                             : USB_ERROR_TIMEOUT;
        CHECK("dev.bulk_after_clear_halt", error == USB_SUCCESS && sent == pending_length,
              "stale receive: -> %d, %u bytes", error, (unsigned)sent);
    } else {
        CHECK("dev.bulk_after_clear_halt", echo(out, in, ECHOES), "echo failed");
    }

}

int main(void) {
    usb_endpoint_t out, in;
    usb_device_t host;
    usb_error_t error;
    unsigned i, ok;
    /* 1 for scenario dev-halt, which runs only the halt test. */
    unsigned halt_test = usbtest_param("halt", 0);

    NOTE("start");
    error = usb_Init(handler, NULL, &standard, USB_DEFAULT_INIT_FLAGS);
    CHECK("dev.init", error == USB_SUCCESS, "usb_Init -> %d", error);
    REQUEST("plug");
    usbtest_wait(&configured, 5000);
    CHECK("dev.configured", configured, "no HOST_CONFIGURE event (%u setups)", setups);
    if (!configured) {
        usb_Cleanup();
        DONE();
        return 0;
    }
    CHECK("dev.role_is_device", usb_GetRole() & USB_ROLE_DEVICE, "role %02X", usb_GetRole());
    host = usb_FindDevice(NULL, NULL, USB_SKIP_HUBS);
    out = usb_GetDeviceEndpoint(host, USB_HOST_TO_DEVICE | 2);
    in = usb_GetDeviceEndpoint(host, USB_DEVICE_TO_HOST | 1);
    CHECK("dev.endpoints", host && out && in, "host %p out %p in %p", (void *)host,
          (void *)out, (void *)in);
    if (!out || !in) {
        usb_Cleanup();
        DONE();
        return 0;
    }
    if (halt_test) {
        halt_and_clear(out, in);
        goto done;
    }
    CHECK("dev.endpoint_max_packet_size", usb_GetEndpointMaxPacketSize(in) == 64, "%u",
          (unsigned)usb_GetEndpointMaxPacketSize(in));
    /* D22: documented to return the size, garbage for NULL on master. */
    {
        size_t size = max_packet_size_null_dirty_hl();
        CHECK("dev.max_packet_size_null_is_zero", size == 0, "%06X", (unsigned)size);
    }

    usbtest_wait(&vendor_out_done, 3000);
    CHECK("dev.vendor_out_data", vendor_out_done && !memcmp(vendor_out, "\1\2\3\4", 4),
          "%02X %02X %02X %02X", vendor_out[0], vendor_out[1], vendor_out[2], vendor_out[3]);

    for (i = ok = 0; i < ECHOES; i++) {
        ok += echo(out, in, i);
    }
    CHECK("dev.bulk_echo", ok == ECHOES, "%u of %u echoes", ok, ECHOES);

done:
    usbtest_pump(100);
    usb_Cleanup();
    DONE();
    return 0;
}

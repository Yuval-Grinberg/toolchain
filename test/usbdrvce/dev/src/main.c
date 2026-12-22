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

#include "test_device.h"

static volatile bool configured, vendor_out_done;
static volatile uint8_t setups;
/* B21: the CX interrupt status when the refused no-data probe (vendor
 * request 0x7E) arrives; bit 3 is command end.  0xFF: never seen. */
static volatile uint8_t probe_cx_isr = 0xFF;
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
    USBTEST_EVENT(event);
    switch (event) {
        case USB_DEFAULT_SETUP_EVENT: {
            const usb_control_setup_t *setup = event_data;
            usb_device_t host = usb_FindDevice(NULL, NULL, USB_SKIP_HUBS);
            setups++;
            if (setup->bmRequestType == (USB_HOST_TO_DEVICE | USB_VENDOR_REQUEST) &&
                setup->bRequest == 0x7E) {
                probe_cx_isr = *(volatile uint8_t *)(0xE20000 + 0x144); /* usbCxIsr */
            }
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

/* A bulk transfer that gives up after BULK_TIMEOUT_MS.  usb_BulkTransfer
 * with retries 0 waits forever (D8), and in device role a receive waits
 * until the host sends: on hardware a host that never answered left the
 * calculator stuck until a reset.  A transfer that times out stays
 * scheduled; usb_Cleanup cancels it. */
#define BULK_TIMEOUT_MS 10000
static volatile bool bulk_done;
static volatile usb_transfer_status_t bulk_status;
static volatile size_t bulk_length;

static usb_error_t bulk_handler(usb_endpoint_t endpoint, usb_transfer_status_t status,
                                size_t transferred, usb_transfer_data_t *data) {
    (void)endpoint; (void)data;
    bulk_status = status;
    bulk_length = transferred;
    bulk_done = true;
    return USB_SUCCESS;
}

static usb_error_t bulk(usb_endpoint_t endpoint, void *buffer, size_t length, size_t *transferred) {
    usb_error_t error;
    bulk_done = false;
    error = usb_ScheduleBulkTransfer(endpoint, buffer, length, bulk_handler, NULL);
    if (error == USB_SUCCESS) {
        error = usbtest_wait(&bulk_done, BULK_TIMEOUT_MS);
    }
    if (error == USB_SUCCESS && bulk_status != USB_TRANSFER_COMPLETED) {
        error = USB_ERROR_FAILED;
    }
    *transferred = bulk_done ? bulk_length : 0;
    return error;
}

static bool echo(usb_endpoint_t out, usb_endpoint_t in, unsigned index) {
    static uint8_t buffer[64];
    size_t received = 0, sent = 0;
    usb_error_t error = bulk(out, buffer, sizeof(buffer), &received);
    if (error != USB_SUCCESS) {
        NOTE("echo %u: receive -> %d", index, error);
        return false;
    }
    error = bulk(in, buffer, received, &sent);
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
        error = pending_done ? bulk(in, pending_buffer, pending_length, &sent)
                             : USB_ERROR_TIMEOUT;
        CHECK("dev.bulk_after_clear_halt", error == USB_SUCCESS && sent == pending_length,
              "stale receive: -> %d, %u bytes", error, (unsigned)sent);
    } else {
        /* Three echoes: the first would get a packet left from the halt
         * (B20), the next two need the data toggle released (B22). */
        unsigned n = 0;
        while (n < 3 && echo(out, in, n)) {
            n++;
        }
        CHECK("dev.bulk_after_clear_halt", n == 3, "%u of 3 echoes", n);
    }

}

int main(void) {
    usb_endpoint_t out, in;
    usb_device_t host;
    usb_error_t error;
    unsigned i, ok;
    /* 1 for scenario dev-halt, which runs only the halt test. */
    unsigned halt_test = usbtest_param("halt", 0);
    /* 3 for scenarios dev-3ep and dev-halt-3ep: one-block FIFO layout. */
    unsigned eps = usbtest_param("eps", 2);

    test_device_endpoints(eps);
    NOTE("start (%u endpoints)", eps);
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
    {
        /* The FIFO layout the library chose at SET_CONFIGURATION: endpoint
         * map (0xE201A0, endpoints 1-4) and FIFO config (0xE201AC, FIFOs
         * 0-3; bits 2-3 blocks - 1, bit 5 enabled).  Two endpoints: OUT 2
         * (first in the descriptor) on FIFO 0 and IN 1 on FIFO 2, two blocks
         * each, FIFOs 1 and 3 off and every other endpoint number pointing
         * at them.  Three: endpoint n on FIFO n-1, one block each. */
        const volatile uint8_t *map = (const volatile uint8_t *)0xE201A0;
        const volatile uint8_t *cfg = (const volatile uint8_t *)0xE201AC;
        bool layout = eps == 2
            ? map[0] == 0x22 && map[1] == 0x00 && map[2] == 0x11 && map[3] == 0x33 &&
              (cfg[0] & 0x3C) == 0x24 && (cfg[2] & 0x3C) == 0x24 && !cfg[1] && !cfg[3]
            : map[0] == 0x00 && map[1] == 0x11 && map[2] == 0x22 && map[3] == 0x33 &&
              (cfg[0] & 0x3C) == 0x20 && (cfg[1] & 0x3C) == 0x20 &&
              (cfg[2] & 0x3C) == 0x20 && !cfg[3];
        CHECK("dev.fifo_layout", layout, "%u eps: map %02X %02X %02X %02X cfg %02X %02X %02X %02X",
              eps, map[0], map[1], map[2], map[3], cfg[0], cfg[1], cfg[2], cfg[3]);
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
        if (!echo(out, in, i)) {
            break; /* a silent host: do not wait out every echo */
        }
        ok++;
    }
    NOTE("B21: CX ISR at the no-data probe %02X", (unsigned)probe_cx_isr);
    CHECK("dev.bulk_echo", ok == ECHOES, "%u of %u echoes", ok, ECHOES);

done:
    usbtest_pump(100);
    usb_Cleanup();
    DONE();
    return 0;
}

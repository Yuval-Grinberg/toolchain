/*
 * T-bulk: blocking bulk transfers against a loopback device (OUT 0x02 echoed
 * by IN 0x81, max packet size 64). Covers transfer lengths around packet,
 * page and qTD boundaries, zero-length packets, USB_AUTO_TERMINATE, and what
 * a retry does to a transfer that already made progress (B11).
 */
#include "usbtest.h"
#include <string.h>

#define BIG (0x5000 + 0x100) /* more than one qTD can hold */

static usb_device_t device;
static volatile bool enabled;
static uint8_t buffer[BIG + 0x1000];
static uint8_t config[64];

static usb_error_t handler(usb_event_t event, void *event_data, usb_callback_data_t *data) {
    (void)data;
    if (event == USB_DEVICE_CONNECTED_EVENT) {
        usb_ResetDevice(event_data);
    } else if (event == USB_DEVICE_ENABLED_EVENT) {
        device = event_data;
        enabled = true;
    }
    return USB_SUCCESS;
}

static void fill(uint8_t *p, size_t n, uint8_t seed) {
    for (size_t i = 0; i < n; i++) {
        p[i] = (uint8_t)(i * 7 + seed + (i >> 8));
    }
}

static size_t check(const uint8_t *p, size_t n, uint8_t seed) {
    for (size_t i = 0; i < n; i++) {
        if (p[i] != (uint8_t)(i * 7 + seed + (i >> 8))) {
            return i;
        }
    }
    return n;
}

/* OUT n bytes from buffer+offset, IN them back, compare. */
static void echo(const char *id, size_t n, size_t offset, unsigned retries) {
    usb_endpoint_t out = usb_GetDeviceEndpoint(device, 0x02);
    usb_endpoint_t in = usb_GetDeviceEndpoint(device, 0x81);
    uint8_t *p = buffer + offset;
    size_t sent = 0, got = 0, good;
    uint8_t seed = (uint8_t)n;
    usb_error_t eo, ei;

    fill(p, n, seed);
    eo = usb_BulkTransfer(out, p, n, retries, &sent);
    memset(p, 0xEE, n);
    ei = n ? usb_BulkTransfer(in, p, n, retries, &got) : USB_SUCCESS;
    good = check(p, n, seed);
    CHECK(id, eo == USB_SUCCESS && ei == USB_SUCCESS && sent == n && got == n && good == n,
          "n=%u out %d sent %u in %d got %u first bad byte %u", (unsigned)n, eo, (unsigned)sent,
          ei, (unsigned)got, (unsigned)good);
}

int main(void) {
    NOTE("start");
    usb_error_t error;
    size_t length;

    usb_Init(handler, NULL, NULL, USB_DEFAULT_INIT_FLAGS);
    REQUEST("plug");
    if (usbtest_wait(&enabled, 3000) != USB_SUCCESS) {
        FAIL("bulk.enabled", "device never enabled");
        DONE();
        return 0;
    }
    length = usb_GetConfigurationDescriptorTotalLength(device, 0);
    error = usb_GetDescriptor(device, USB_CONFIGURATION_DESCRIPTOR, 0, config,
                              length < sizeof(config) ? length : sizeof(config), &length);
    if (error == USB_SUCCESS) {
        error = usb_SetConfiguration(device, (usb_configuration_descriptor_t *)config, length);
    }
    CHECK("bulk.configured", error == USB_SUCCESS, "-> %d (length %u)", error, (unsigned)length);
    CHECK("bulk.endpoints", usb_GetDeviceEndpoint(device, 0x02) && usb_GetDeviceEndpoint(device, 0x81),
          "bulk endpoints missing");

    {
        usb_endpoint_t out = usb_GetDeviceEndpoint(device, 0x02);
        usb_endpoint_t in = usb_GetDeviceEndpoint(device, 0x81);
        CHECK("bulk.ep_device", usb_GetEndpointDevice(out) == device, "device mismatch");
        CHECK("bulk.ep_address", usb_GetEndpointAddress(out) == 0x02 && usb_GetEndpointAddress(in) == 0x81,
              "addresses %02X %02X", usb_GetEndpointAddress(out), usb_GetEndpointAddress(in));
        CHECK("bulk.ep_type", usb_GetEndpointTransferType(in) == USB_BULK_TRANSFER,
              "type %d", usb_GetEndpointTransferType(in));
        CHECK("bulk.ep_mps", usb_GetEndpointMaxPacketSize(in) == 64,
              "mps %u", (unsigned)usb_GetEndpointMaxPacketSize(in));
        CHECK("bulk.ep_flags_default", usb_GetEndpointFlags(out) == 0, "flags %06X",
              (unsigned)usb_GetEndpointFlags(out));
    }

    echo("bulk.len_1", 1, 0, 3);
    echo("bulk.len_63", 63, 0, 3);
    echo("bulk.len_64", 64, 0, 3);
    echo("bulk.len_65", 65, 0, 3);
    echo("bulk.len_512", 512, 0, 3);
    echo("bulk.page_crossing", 600, 0x1000 - 300, 3);
    echo("bulk.len_4096_unaligned", 4096, 1, 3);
    echo("bulk.len_20k_one_qtd", 0x5000, 0, 3);
    echo("bulk.len_over_one_qtd", BIG, 0x0FC0, 3);

    /* Zero-length OUT: the peer sees exactly one empty packet (post check). */
    {
        size_t sent = 1;
        error = usb_BulkTransfer(usb_GetDeviceEndpoint(device, 0x02), buffer, 0, 3, &sent);
        CHECK("bulk.zlp_out", error == USB_SUCCESS && sent == 0, "-> %d sent %u", error, (unsigned)sent);
    }
    /* USB_AUTO_TERMINATE appends a ZLP to a k*MPS OUT (post check counts it). */
    {
        usb_endpoint_t out = usb_GetDeviceEndpoint(device, 0x02);
        usb_SetEndpointFlags(out, USB_AUTO_TERMINATE);
        CHECK("bulk.flags_roundtrip", usb_GetEndpointFlags(out) == USB_AUTO_TERMINATE,
              "flags %06X", (unsigned)usb_GetEndpointFlags(out));
        echo("bulk.auto_terminate_128", 128, 0, 3);
        usb_SetEndpointFlags(out, 0);
    }
    NOTE("zlp checks done");

    /* One transaction error in the second qTD of a two-qTD OUT, with retries. */
    REQUEST("fault error ep=2 dir=0 after=1 count=1");
    echo("bulk.retry_after_partial_progress", BIG, 0x0FC0, 3);

    usb_Cleanup();
    DONE();
    return 0;
}

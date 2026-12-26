/*
 * T-dev-dma: device-role DMA that never finishes or fails (B6, fix F8).
 * The host injects the faults (Host.dma_faults in the harness): "drop" never
 * answers a DMA, as when the host stops draining the FIFO or goes away;
 * "error" answers it with an error, which CEmu turns into DmaErr.
 *
 * Host side (see _dev_dma_script in scenarios.py): enumerate and configure,
 * then a configuration descriptor whose data stage DMA fails, then one whose
 * DMA is dropped (both must STALL, the second after about 250 ms), the same
 * for the second packet of a 100-byte string descriptor, then the
 * commands below. Command = vendor OUT 0x40/0x03, no data, wValue = case:
 *   1  bulk IN 8 bytes, DMA dropped:   FAILED|ERROR after about 250 ms
 *   2  bulk IN 8 bytes, DMA error:     FAILED|BUS_ERROR at once
 *   3  bulk IN 8 bytes, no fault:      COMPLETED (the endpoint still works)
 *   4  bulk IN 8 bytes, DMA dropped, then the host resets the bus after
 *      about 20 ms: the wait ends at the reset; then the host enumerates
 *      the calculator again
 *   5  done
 */
#include "usbtest.h"

#include "test_device.h"

/* A second string, 100 bytes: its answer takes two packets (B30). */
static uint16_t long_string[50] = { sizeof(long_string) | USB_STRING_DESCRIPTOR << 8 };
static const usb_string_descriptor_t *const dma_strings[] = {
    &product, (const usb_string_descriptor_t *)long_string,
};
static const usb_standard_descriptors_t dma_standard = {
    .device = &device_descriptor,
    .configurations = configurations,
    .langids = &langids,
    .numStrings = 2,
    .strings = dma_strings,
};

static volatile bool configured, command, transfer_done;
static volatile uint16_t command_case;
static volatile usb_transfer_status_t transfer_status;
static volatile size_t transfer_length;
static uint8_t payload[8] = { 'D', 'M', 'A', '-', 'O', 'K', '!', '\n' };

static usb_error_t handler(usb_event_t event, void *event_data, usb_callback_data_t *data) {
    (void)data;
    switch (event) {
        case USB_DEFAULT_SETUP_EVENT: {
            const usb_control_setup_t *setup = event_data;
            if (setup->bmRequestType == (USB_HOST_TO_DEVICE | USB_VENDOR_REQUEST) &&
                setup->bRequest == 0x03 && setup->wLength == 0) {
                command_case = setup->wValue;
                command = true;
                usb_ScheduleDefaultControlTransfer(usb_FindDevice(NULL, NULL, USB_SKIP_HUBS),
                                                   setup, NULL, NULL, NULL);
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

static usb_error_t sent(usb_endpoint_t endpoint, usb_transfer_status_t status,
                        size_t transferred, usb_transfer_data_t *data) {
    (void)endpoint; (void)data;
    transfer_status = status;
    transfer_length = transferred;
    transfer_done = true;
    return USB_SUCCESS;
}

/* Sends payload on 0x81; returns the milliseconds until its callback. */
static uint32_t send(usb_error_t *error) {
    usb_endpoint_t in = usb_GetDeviceEndpoint(usb_FindDevice(NULL, NULL, USB_SKIP_HUBS), 0x81);
    uint32_t start = usb_GetCycleCounter();
    transfer_done = false;
    *error = in ? usb_ScheduleBulkTransfer(in, payload, sizeof(payload), sent, NULL)
                : USB_ERROR_INVALID_PARAM;
    if (*error == USB_SUCCESS) {
        *error = usbtest_wait(&transfer_done, 2000);
    }
    return usbtest_ms_since(start);
}

int main(void) {
    usb_error_t error;
    uint32_t ms;

    NOTE("start");
    error = usb_Init(handler, NULL, &dma_standard, USB_DEFAULT_INIT_FLAGS);
    CHECK("dev.init", error == USB_SUCCESS, "usb_Init -> %d", error);
    REQUEST("plug");
    usbtest_wait(&configured, 5000);
    CHECK("dev.configured", configured, "no HOST_CONFIGURE event");

    while (configured) {
        command = false;
        if (usbtest_wait(&command, 10000) != USB_SUCCESS) {
            NOTE("no command from the host");
            break;
        }
        if (command_case == 5) {
            break;
        }
        ms = send(&error);
        NOTE("case %u: -> %d, done %d, status %02X, %u bytes, %lu ms", command_case, error,
             transfer_done, transfer_status, (unsigned)transfer_length, (unsigned long)ms);
        switch (command_case) {
            case 1:
                CHECK("dev.bulk_dma_timeout",
                      transfer_done && transfer_status == (USB_TRANSFER_FAILED | USB_TRANSFER_ERROR) &&
                      ms >= 240 && ms <= 300,
                      "-> %d, done %d, status %02X after %lu ms (expected FAILED|ERROR after 250)",
                      error, transfer_done, transfer_status, (unsigned long)ms);
                break;
            case 2:
                CHECK("dev.bulk_dma_error",
                      transfer_done &&
                      transfer_status == (USB_TRANSFER_FAILED | USB_TRANSFER_BUS_ERROR) && ms < 50,
                      "-> %d, done %d, status %02X after %lu ms", error, transfer_done,
                      transfer_status, (unsigned long)ms);
                break;
            case 3:
                CHECK("dev.bulk_after_dma_faults",
                      transfer_done && transfer_status == USB_TRANSFER_COMPLETED &&
                      transfer_length == sizeof(payload),
                      "-> %d, done %d, status %02X, %u bytes", error, transfer_done,
                      transfer_status, (unsigned)transfer_length);
                break;
            case 4:
                CHECK("dev.bulk_dma_reset_ends_wait",
                      transfer_done && (transfer_status & USB_TRANSFER_FAILED) && ms < 150,
                      "-> %d, done %d, status %02X after %lu ms (the reset came after ~20)",
                      error, transfer_done, transfer_status, (unsigned long)ms);
                configured = false;
                usbtest_wait(&configured, 5000);
                CHECK("dev.configured_after_reset", configured, "not configured again");
                break;
            default:
                NOTE("unknown case %u", command_case);
                break;
        }
    }
    usb_Cleanup();
    DONE();
    return 0;
}

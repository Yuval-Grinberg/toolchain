/*
 * T-ctrl: blocking and scheduled control transfers on the host side.
 * Audit item D8 (retries semantics); error mapping for STALL / NO_DEVICE.
 * The peer is VendorTestDevice (harness/cemu_usb_peer/device.py).
 */
#include "usbtest.h"

#include <string.h>

static usb_device_t device;
static volatile bool enabled, disconnected, done;
static usb_transfer_status_t done_status;

static usb_error_t handler(usb_event_t event, void *event_data, usb_callback_data_t *data) {
    (void)data;
    if (event == USB_DEVICE_CONNECTED_EVENT) {
        usb_ResetDevice(event_data);
    } else if (event == USB_DEVICE_ENABLED_EVENT) {
        device = event_data;
        enabled = true;
    } else if (event == USB_DEVICE_DISCONNECTED_EVENT) {
        disconnected = true;
    }
    return USB_SUCCESS;
}

static usb_error_t on_done(usb_endpoint_t endpoint, usb_transfer_status_t status,
                           size_t transferred, usb_transfer_data_t *data) {
    (void)endpoint;
    (void)transferred;
    (void)data;
    done_status = status;
    done = true;
    return USB_SUCCESS;
}

/* Vendor OUT request 0x01: the peer fails the first `errors` attempts of id `id`. */
static usb_error_t flaky(unsigned id, unsigned errors, unsigned retries) {
    usb_control_setup_t setup = { 0x40, 0x01, errors, id, 0 };
    return usb_ControlTransfer(usb_GetDeviceEndpoint(device, 0), &setup, NULL, retries, NULL);
}

/* B11, control side: a data stage that halts after its first qTD is done.
 * 0x5100 bytes is more than one qTD holds, so the data stage is two qTDs
 * (as in bulk.len_over_one_qtd); the second fails and halts (CEmu halts a
 * qTD at its first transaction error, as if its error count ran out). The restart from SETUP must begin the first qTD again at its own
 * start, although the controller moved its offset past what it received. */
#define CTRL_BIG (0x5000 + 0x100)
static uint8_t page_area[CTRL_BIG + 0x1000];

static void control_restart_after_progress(void) {
    uint8_t *start = page_area + 0x0FC0;
    usb_control_setup_t setup = { 0xC0, 0x03, CTRL_BIG, 0, CTRL_BIG };
    size_t transferred = 0, bad = 0, stray = 0;
    usb_error_t error;
    memset(page_area, 0xAA, sizeof(page_area));
    REQUEST("fault error type=control ep=0 dir=1 after=1 count=1");
    usbtest_sync("fault-registered"); /* the runner reads REQ lines between slices */
    error = usb_ControlTransfer(usb_GetDeviceEndpoint(device, 0), &setup, start, 3, &transferred);
    for (size_t k = 0; k < sizeof(page_area); k++) {
        uint8_t *at = &page_area[k];
        if (at >= start && at < start + CTRL_BIG) {
            bad += *at != (uint8_t)(at - start);
        } else {
            stray += *at != 0xAA;
        }
    }
    NOTE("control IN of 0x5100 bytes with a halted second qTD: -> %d, %u bytes, %u wrong, "
         "%u written outside", error, (unsigned)transferred, (unsigned)bad, (unsigned)stray);
    CHECK("ctrl.retry_after_partial_progress",
          error == USB_SUCCESS && transferred == CTRL_BIG && !bad && !stray,
          "-> %d, %u bytes, %u wrong, %u written outside the buffer", error,
          (unsigned)transferred, (unsigned)bad, (unsigned)stray);
}

int main(void) {
    NOTE("start");
    usb_error_t error;
    static uint8_t buffer[64];
    size_t transferred = 0;

    usb_Init(handler, NULL, NULL, USB_DEFAULT_INIT_FLAGS);
    REQUEST("plug");
    if (usbtest_wait(&enabled, 3000) != USB_SUCCESS) {
        FAIL("ctrl.enabled", "device never enabled");
        DONE();
        return 0;
    }

    NOTE("ep0 %p", (void *)usb_GetDeviceEndpoint(device, 0));
    /* STALL maps to USB_ERROR_FAILED, not retried. */
    {
        usb_control_setup_t setup = { 0x40, 0x02, 0, 0, 0 };
        error = usb_ControlTransfer(usb_GetDeviceEndpoint(device, 0), &setup, NULL, 5, NULL);
        CHECK("ctrl.stall_is_failed", error == USB_ERROR_FAILED, "STALL -> %d", error);
        /* The default control pipe recovers after a STALL. */
        error = flaky(8, 0, 1);
        CHECK("ctrl.pipe_usable_after_stall", error == USB_SUCCESS, "-> %d", error);
    }

    /* IN data stage: transferred reports the bytes received. */
    {
        usb_control_setup_t setup = { 0xC0, 0x03, 5, 0, 16 };
        error = usb_ControlTransfer(usb_GetDeviceEndpoint(device, 0), &setup, buffer, 1, &transferred);
        CHECK("ctrl.in_short_transferred", error == USB_SUCCESS && transferred == 5 &&
              buffer[4] == 4, "-> %d, transferred %u", error, (unsigned)transferred);
    }

    /* Unplug while a transfer is NAKed forever: status carries NO_DEVICE. */
    {
        static usb_control_setup_t setup = { 0x40, 0x04, 0, 0, 0 };
        error = usb_ScheduleControlTransfer(usb_GetDeviceEndpoint(device, 0), &setup, NULL,
                                            on_done, NULL);
        CHECK("ctrl.schedule", error == USB_SUCCESS, "-> %d", error);
        usbtest_pump(20);
        CHECK("ctrl.nak_pending", !done, "transfer finished while NAKed (status %02X)", done_status);
        REQUEST("unplug");
        usbtest_wait(&done, 1000);
        CHECK("ctrl.unplug_no_device", done && (done_status & USB_TRANSFER_NO_DEVICE),
              "done %d status %02X", done, done_status);
        usbtest_wait(&disconnected, 500);
        CHECK("ctrl.disconnected", disconnected, "no DISCONNECTED event");
    }

    /* Phase 2: retries on a fresh device (B10: the first retry may hang). */
    enabled = false;
    REQUEST("plug");
    if (usbtest_wait(&enabled, 3000) != USB_SUCCESS) {
        FAIL("ctrl.replugged", "device never re-enabled");
    } else {
        PASS("ctrl.replugged");
        /* Header: "retries: How many times to retry the transfer before timing out." */
        error = flaky(1, 0, 1);
        CHECK("ctrl.no_errors_retries_1", error == USB_SUCCESS, "-> %d", error);
        error = flaky(2, 1, 2);
        CHECK("ctrl.one_error_retries_2", error == USB_SUCCESS, "-> %d", error);
        /* Header (D8, documented 2026-12-19): retries counts attempts, so
         * retries=1 is a single attempt and one error times out. */
        error = flaky(3, 1, 1);
        NOTE("one error with retries=1 -> %d", error);
        CHECK("ctrl.retries_1_is_one_attempt", error == USB_ERROR_TIMEOUT, "-> %d", error);
        /* Actual contract: retries = total attempts; exhaustion reports TIMEOUT. */
        error = flaky(4, 3, 3);
        CHECK("ctrl.retries_is_total_attempts", error == USB_ERROR_TIMEOUT,
              "3 errors with retries=3 -> %d", error);
        error = flaky(5, 2, 3);
        CHECK("ctrl.last_attempt_succeeds", error == USB_SUCCESS, "2 errors with retries=3 -> %d", error);
        /* retries = 0 retries forever (undocumented second "forever"). */
        error = flaky(6, 25, 0);
        CHECK("ctrl.retries_0_is_forever", error == USB_SUCCESS, "25 errors with retries=0 -> %d", error);
        error = flaky(7, 25, USB_RETRY_FOREVER);
        CHECK("ctrl.retry_forever", error == USB_SUCCESS, "25 errors with USB_RETRY_FOREVER -> %d", error);
        control_restart_after_progress();
    }

    usb_Cleanup();
    DONE();
    return 0;
}

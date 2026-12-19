/*
 * Phase 3c BW-dev: device-role throughput. The calculator is the device
 * (test_device.h: bulk OUT ep 2, bulk IN ep 1, 64-byte packets) and the PC
 * (pc_host.py bw-dev) or CEmu's scripted host streams through the FIFOs and
 * DMA. Param "kib" (default 64) is the size of each stream.
 *
 * Protocol with the host script (_bwdev_script in scenarios.py), in order:
 *   1. bulk OUT ep 2: kib KiB in 4 KiB chunks; chunk n starts with n (16
 *      bits, little endian), the rest is bwdev_pattern (the same on both
 *      sides). Received with two 4 KiB transfers in turn; every chunk is
 *      checked.
 *   2. bulk IN ep 1: the same kib KiB, sent the same way; the host checks.
 *   3. vendor IN 0xC0/0x11, 64 bytes, as often as the host likes (the CX
 *      path); answered from the reference pattern.
 *   4. vendor OUT 0x40/0x12, no data: done.
 *
 * The real figure is the host's (time on the bus side); the calculator
 * reports its own: OUT from the first chunk's completion to the last (the
 * first chunk is not counted: it waits for the host to start), IN from the
 * first send to the last completion. In CEmu the device role is not
 * budgeted and the scripted host sends one packet per millisecond, so CEmu
 * checks the protocol and the data, not the speed.
 */
#include <string.h>
#include <usbdrvce.h>

#include "usbtest.h"
#include "test_device.h"

#define CHUNK 4096
#define WAIT_MS 60000

static uint8_t ring[2][CHUNK];
static uint8_t reference[CHUNK];
static volatile bool configured, finished;
static volatile unsigned ctrl_count;

static usb_error_t handler(usb_event_t event, void *event_data, usb_callback_data_t *data) {
    (void)data;
    if (event == USB_HOST_CONFIGURE_EVENT) {
        configured = true;
    } else if (event == USB_DEFAULT_SETUP_EVENT) {
        const usb_control_setup_t *setup = event_data;
        usb_device_t host = usb_FindDevice(NULL, NULL, USB_SKIP_HUBS);
        if (setup->bmRequestType == (USB_DEVICE_TO_HOST | USB_VENDOR_REQUEST) &&
            setup->bRequest == 0x11 && setup->wLength <= CHUNK) {
            ctrl_count++;
            usb_ScheduleDefaultControlTransfer(host, setup, reference, NULL, NULL);
            return USB_IGNORE;
        }
        if (setup->bmRequestType == (USB_HOST_TO_DEVICE | USB_VENDOR_REQUEST) &&
            setup->bRequest == 0x12 && !setup->wLength) {
            finished = true;
            usb_ScheduleDefaultControlTransfer(host, setup, NULL, NULL, NULL);
            return USB_IGNORE;
        }
    }
    return USB_SUCCESS;
}

/* Byte i of every chunk (bytes 0 and 1 then carry the chunk number). */
static void make_reference(void) {
    for (unsigned i = 0; i < CHUNK; i++) {
        reference[i] = (uint8_t)(i * 7 + (i >> 8) * 13 + 1);
    }
}

static volatile bool slot_done[2];
static volatile size_t slot_length[2];
static volatile usb_transfer_status_t slot_status[2];

static usb_error_t slot_handler(usb_endpoint_t endpoint, usb_transfer_status_t status,
                                size_t transferred, usb_transfer_data_t *data) {
    unsigned slot = (unsigned)data;
    (void)endpoint;
    slot_status[slot] = status;
    slot_length[slot] = transferred;
    slot_done[slot] = true;
    return USB_SUCCESS;
}

/* Cycles spent inside usb_HandleEvents while streaming: the library's
 * work (and any interrupt that lands in it); the rest of a stream's time is
 * the wait loop, which is nearly all waiting for the host. */
static uint32_t handle_cycles;

static bool wait_slot(unsigned slot) {
    uint32_t start = usb_GetCycleCounter();
    while (!slot_done[slot]) {
        uint32_t t0 = usbtest_now();
        usb_error_t error = usb_HandleEvents();
        handle_cycles += usbtest_now() - t0;
        if (error != USB_SUCCESS || usbtest_ms_since(start) >= WAIT_MS) {
            return false;
        }
    }
    return slot_status[slot] == USB_TRANSFER_COMPLETED && slot_length[slot] == CHUNK;
}

static bool schedule(usb_endpoint_t ep, unsigned slot) {
    slot_done[slot] = false;
    return usb_ScheduleBulkTransfer(ep, ring[slot], CHUNK, slot_handler,
                                    (usb_transfer_data_t *)slot) == USB_SUCCESS;
}

/* Receives `chunks` chunks; returns how many arrived intact and in order. */
static unsigned receive_stream(usb_endpoint_t out, unsigned chunks, uint32_t *cycles) {
    unsigned good = 0, n;
    uint32_t first = 0;
    bool ok = schedule(out, 0) && (chunks < 2 || schedule(out, 1));
    for (n = 0; ok && n < chunks; n++) {
        unsigned slot = n & 1;
        uint8_t *chunk = ring[slot];
        if (!wait_slot(slot)) {
            NOTE("out chunk %u: status %02X, %u bytes", n, (unsigned)slot_status[slot],
                 (unsigned)slot_length[slot]);
            break;
        }
        if (!n) {
            first = usbtest_now();
        }
        if (chunk[0] == (uint8_t)n && chunk[1] == (uint8_t)(n >> 8) &&
            !memcmp(chunk + 2, reference + 2, CHUNK - 2)) {
            good++;
        } else if (good == n) {
            NOTE("out chunk %u: number %02X%02X or data wrong", n, chunk[1], chunk[0]);
        }
        if (n + 2 < chunks) {
            ok = schedule(out, slot);
        }
    }
    *cycles = usbtest_now() - first;
    return good;
}

/* Sends `chunks` chunks; returns how many completed. */
static unsigned send_stream(usb_endpoint_t in, unsigned chunks, uint32_t *cycles) {
    unsigned sent = 0, n;
    uint32_t start = usbtest_now();
    for (n = 0; n < chunks; n++) {
        unsigned slot = n & 1;
        if (n >= 2) {
            if (!wait_slot(slot)) {
                break;
            }
            sent++;
        }
        memcpy(ring[slot], reference, CHUNK);
        ring[slot][0] = (uint8_t)n;
        ring[slot][1] = (uint8_t)(n >> 8);
        if (!schedule(in, slot)) {
            break;
        }
    }
    for (; sent < n; sent++) {
        if (!wait_slot(sent & 1)) {
            NOTE("in chunk %u: status %02X, %u bytes", sent, (unsigned)slot_status[sent & 1],
                 (unsigned)slot_length[sent & 1]);
            break;
        }
    }
    *cycles = usbtest_now() - start;
    return sent;
}

static uint32_t bytes_per_second(uint32_t bytes, uint32_t cycles) {
    return (uint32_t)((uint64_t)bytes * 48000000 / (cycles ? cycles : 1));
}

int main(void) {
    usb_error_t error;
    uint32_t cycles;
    unsigned chunks, got;

    NOTE("start");
    chunks = usbtest_param("kib", 64) / 4;
    make_reference();
    usbtest_stopwatch_start();
    error = usb_Init(handler, NULL, &standard, USB_DEFAULT_INIT_FLAGS);
    CHECK("bwdev.init", error == USB_SUCCESS, "usb_Init -> %d", error);
    REQUEST("plug");
    usbtest_wait(&configured, WAIT_MS);
    CHECK("bwdev.configured", configured, "no HOST_CONFIGURE event");
    if (configured) {
        usb_device_t host = usb_FindDevice(NULL, NULL, USB_SKIP_HUBS);
        usb_endpoint_t out = usb_GetDeviceEndpoint(host, USB_HOST_TO_DEVICE | 2);
        usb_endpoint_t in = usb_GetDeviceEndpoint(host, USB_DEVICE_TO_HOST | 1);

        /* BW-cpu for the device role (CEmu): the library's cycles per
         * stream, from the profile (usbtest_profile is a no-op on hardware) */
        usbtest_profile(true, "dev_out");
        handle_cycles = 0;
        got = receive_stream(out, chunks, &cycles);
        usbtest_profile(false, "dev_out");
        CHECK("bwdev.out_intact", got == chunks, "%u of %u chunks", got, chunks);
        METRIC_TOL("bwdev/out_Bps", bytes_per_second((chunks - 1) * CHUNK, cycles), "B/s",
                   "1.0");
        METRIC_TOL("bwdev/out_handle_events_permille",
                   (uint32_t)((uint64_t)handle_cycles * 1000 / (cycles ? cycles : 1)),
                   "permille", "1.0");

        usbtest_profile(true, "dev_in");
        handle_cycles = 0;
        got = send_stream(in, chunks, &cycles);
        usbtest_profile(false, "dev_in");
        CHECK("bwdev.in_sent", got == chunks, "%u of %u chunks", got, chunks);
        METRIC_TOL("bwdev/in_Bps", bytes_per_second(chunks * CHUNK, cycles), "B/s", "1.0");
        METRIC_TOL("bwdev/in_handle_events_permille",
                   (uint32_t)((uint64_t)handle_cycles * 1000 / (cycles ? cycles : 1)),
                   "permille", "1.0");

        usbtest_wait(&finished, WAIT_MS);
        CHECK("bwdev.host_finished", finished, "%u vendor INs, no done request",
              ctrl_count);
        METRIC("bwdev/vendor_in_count", ctrl_count, "requests");
    }
    usbtest_pump(100);
    usb_Cleanup();
    DONE();
    return 0;
}

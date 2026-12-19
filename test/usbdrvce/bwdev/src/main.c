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
 * Param "sync" 1 (bw-dev-4m): before streaming, the host polls the ready
 * request (vendor IN 0xC0/0x13, stream.h) until the first transfer is
 * queued; then every chunk is timed.  The calculator also waits for that
 * first poll before fetching its endpoints: the PC's second
 * SET_CONFIGURATION (pyusb sends one after the kernel's) rebuilds them and
 * cancels queued transfers.  Without sync (bw-dev, bw-dev-burst) a run
 * passes only when [enter] is pressed after it (as the steps say).  Param "work" 1: a unit of app work
 * runs between usb_HandleEvents calls, and its rate against its idle rate
 * is reported as headroom.  With sym_freeList* params the free pool blocks
 * are compared before and after the streams (bwdev.pool_intact).
 *
 * The real figure is the host's (time on the bus side); the calculator
 * reports its own: OUT from the first chunk's completion to the last (the
 * first chunk is not counted: it waits for the host to start), IN from the
 * first send to the last completion. In CEmu the device role is not
 * budgeted and the scripted host sends one packet per millisecond, so CEmu
 * checks the protocol and the data, not the speed.
 */
#include <stdio.h>
#include <string.h>
#include <usbdrvce.h>

#include "usbtest.h"
#include "test_device.h"
#include "stream.h"

#define CHUNK 4096
#define WAIT_MS 60000

static uint8_t ring[2][CHUNK];
static uint8_t reference[CHUNK];
static volatile bool configured, finished;
static volatile unsigned ctrl_count;

/* Diagnostics: events by number, and SET_CONFIGURATION requests seen. */
static uint8_t event_count[32], set_config_count;

static void note_events(const char *when) {
    char text[96], *p = text;
    for (unsigned e = 0; e < 32 && p < text + sizeof(text) - 12; e++) {
        if (event_count[e]) {
            p += sprintf(p, " e%u:%u", e, event_count[e]);
        }
    }
    *p = 0;
    NOTE("events %s:%s setconf:%u", when, text, set_config_count);
}

static usb_error_t handler(usb_event_t event, void *event_data, usb_callback_data_t *data) {
    (void)data;
    if ((unsigned)event < 32 && event_count[event] < 255) {
        event_count[event]++;
    }
    if (event == USB_DEFAULT_SETUP_EVENT) {
        const usb_control_setup_t *setup = event_data;
        if (!setup->bmRequestType && setup->bRequest == 9 && set_config_count < 255) {
            set_config_count++;
        }
    }
    if (event == USB_HOST_CONFIGURE_EVENT) {
        configured = true;
    } else if (event == USB_DEFAULT_SETUP_EVENT) {
        const usb_control_setup_t *setup = event_data;
        usb_device_t host = usb_FindDevice(NULL, NULL, USB_SKIP_HUBS);
        if (stream_setup(setup, host)) {
            return USB_IGNORE;
        }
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

/* Cycles spent inside usb_HandleEvents while streaming
 * (stream_handle_cycles): the library's work (and any interrupt that lands
 * in it); the rest of a stream's time is the wait loop, which is nearly all
 * waiting for the host.  Each completed wait adds to the stream's time. */
static bool wait_slot(unsigned slot) {
    uint32_t start = usb_GetCycleCounter();
    while (!slot_done[slot]) {
        if (stream_events() != USB_SUCCESS || usbtest_ms_since(start) >= WAIT_MS) {
            return false;
        }
    }
    stream_clock_mark();
    return slot_status[slot] == USB_TRANSFER_COMPLETED && slot_length[slot] == CHUNK;
}

static bool sync;

static bool schedule(usb_endpoint_t ep, unsigned slot) {
    slot_done[slot] = false;
    return usb_ScheduleBulkTransfer(ep, ring[slot], CHUNK, slot_handler,
                                    (usb_transfer_data_t *)slot) == USB_SUCCESS;
}

/* Receives `chunks` chunks; returns how many arrived intact and in order. */
static unsigned receive_stream(usb_endpoint_t out, unsigned chunks, uint32_t *cycles) {
    unsigned good = 0, n;
    bool ok = schedule(out, 0) && (chunks < 2 || schedule(out, 1));
    stream_clock_start();
    stream_ready = ok;  /* the host may start now (sync) */
    for (n = 0; ok && n < chunks; n++) {
        unsigned slot = n & 1;
        uint8_t *chunk = ring[slot];
        if (!wait_slot(slot)) {
            NOTE("out chunk %u: status %02X, %u bytes", n, (unsigned)slot_status[slot],
                 (unsigned)slot_length[slot]);
            break;
        }
        if (!n && !sync) {
            stream_clock_start();  /* the first chunk waited for the host */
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
    stream_ready = 0;
    *cycles = stream_elapsed;
    return good;
}

/* Sends `chunks` chunks; returns how many completed. */
static unsigned send_stream(usb_endpoint_t in, unsigned chunks, uint32_t *cycles) {
    unsigned sent = 0, n;
    stream_clock_start();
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
        if (n == 1 || chunks == 1) {
            stream_ready = 1;  /* both slots queued: the host may read (sync) */
        }
    }
    for (; sent < n; sent++) {
        if (!wait_slot(sent & 1)) {
            NOTE("in chunk %u: status %02X, %u bytes", sent, (unsigned)slot_status[sent & 1],
                 (unsigned)slot_length[sent & 1]);
            break;
        }
    }
    stream_ready = 0;
    *cycles = stream_elapsed;
    return sent;
}

int main(void) {
    usb_error_t error;
    uint32_t cycles;
    unsigned chunks, got;
    unsigned list32, list64, free32 = 0, free64 = 0;
    uint32_t idle_rate = 0;

    NOTE("start");
    chunks = usbtest_param("kib", 64) / 4;
    sync = usbtest_param("sync", 0);
    stream_work = usbtest_param("work", 0);
    list32 = usbtest_param("sym_freeList32Align32", 0);
    list64 = usbtest_param("sym_freeList64Align256", 0);
    make_reference();
    usbtest_stopwatch_start();
    error = usb_Init(handler, NULL, &standard, USB_DEFAULT_INIT_FLAGS);
    CHECK("bwdev.init", error == USB_SUCCESS, "usb_Init -> %d", error);
    if (stream_work) {
        idle_rate = stream_idle_rate(300);
        METRIC_TOL("bwdev/idle_work_per_s", idle_rate, "units/s", "1.0");
    }
    REQUEST("plug");
    usbtest_wait(&configured, WAIT_MS);
    CHECK("bwdev.configured", configured, "no HOST_CONFIGURE event");
    if (configured && sync) {
        /* the host's own SET_CONFIGURATION is done (stream.h) */
        CHECK("bwdev.host_polled", stream_wait_host(WAIT_MS), "no ready poll");
    }
    if (configured) {
        usb_device_t host = usb_FindDevice(NULL, NULL, USB_SKIP_HUBS);
        usb_endpoint_t out = usb_GetDeviceEndpoint(host, USB_HOST_TO_DEVICE | 2);
        note_events("configured");
        usb_endpoint_t in = usb_GetDeviceEndpoint(host, USB_DEVICE_TO_HOST | 1);

        /* BW-cpu for the device role (CEmu): the library's cycles per
         * stream, from the profile (usbtest_profile is a no-op on hardware) */
        if (list32 && list64) {
            free32 = stream_pool_free(list32);
            free64 = stream_pool_free(list64);
        }
        usbtest_profile(true, "dev_out");
        stream_handle_cycles = stream_work_units = 0;
        got = receive_stream(out, chunks, &cycles);
        usbtest_profile(false, "dev_out");
        note_events("after out");
        CHECK("bwdev.out_intact", got == chunks, "%u of %u chunks", got, chunks);
        METRIC_TOL("bwdev/out_Bps",
                   stream_bytes_per_second((sync ? chunks : chunks - 1) * CHUNK, cycles), "B/s",
                   "1.0");
        METRIC_TOL("bwdev/out_handle_events_permille",
                   stream_permille(stream_handle_cycles, cycles), "permille", "1.0");
        if (stream_work) {
            METRIC_TOL("bwdev/out_headroom_permille",
                       stream_headroom_permille(idle_rate, stream_work_units, cycles),
                       "permille", "1.0");
        }

        usbtest_profile(true, "dev_in");
        stream_handle_cycles = stream_work_units = 0;
        got = send_stream(in, chunks, &cycles);
        usbtest_profile(false, "dev_in");
        note_events("after in");
        CHECK("bwdev.in_sent", got == chunks, "%u of %u chunks", got, chunks);
        METRIC_TOL("bwdev/in_Bps", stream_bytes_per_second(chunks * CHUNK, cycles), "B/s", "1.0");
        METRIC_TOL("bwdev/in_handle_events_permille",
                   stream_permille(stream_handle_cycles, cycles), "permille", "1.0");
        if (stream_work) {
            METRIC_TOL("bwdev/in_headroom_permille",
                       stream_headroom_permille(idle_rate, stream_work_units, cycles),
                       "permille", "1.0");
        }

        usbtest_wait(&finished, WAIT_MS);
        CHECK("bwdev.host_finished", finished, "%u vendor INs, no done request",
              ctrl_count);
        METRIC("bwdev/vendor_in_count", ctrl_count, "requests");
        usbtest_pump(100);  /* the done request's status stage */
        if (list32 && list64) {
            /* Every transfer and control request is done: the pools must be
             * as they were before the streams. */
            unsigned now32 = stream_pool_free(list32), now64 = stream_pool_free(list64);
            CHECK("bwdev.pool_intact", now32 == free32 && now64 == free64,
                  "free 32/64-byte blocks %u/%u, %u/%u before", now32, now64, free32, free64);
        }
    }
    usbtest_pump(100);
    usb_Cleanup();
    DONE();
    return 0;
}

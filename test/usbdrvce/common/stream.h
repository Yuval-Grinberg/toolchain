/*
 * Helpers shared by the device-role streaming tests (bwdev, frames).
 *
 * - Time is added up per completed transfer (stream_clock_*), so a stream
 *   longer than the 32-bit cycle counter's 89 s cannot wrap it: only one
 *   wait (at most WAIT_MS) is ever measured at once.
 * - The ready handshake: the host polls vendor IN 0xC0/0x13 (1 byte) and
 *   starts streaming only when it reads 1, i.e. once the first transfer is
 *   queued.  Without it the first packets arrive while the program still
 *   waits for [enter]; CEmu then strands them (it does not raise a FIFO's OUT
 *   status again while the FIFO holds data), and the first chunk's time
 *   includes the wait.
 *   The first poll also tells the calculator the host has finished
 *   configuring it (stream_polled): a PC sends SET_CONFIGURATION during
 *   enumeration and often again from the app (pyusb does), and usbdrvce
 *   handles each by rebuilding the endpoints, which cancels queued transfers
 *   (USB_TRANSFER_CANCELLED | USB_TRANSFER_NO_DEVICE) and leaves endpoint
 *   handles from before stale.  So stream_wait_host() waits for the first
 *   poll before the program fetches its endpoints.
 * - CPU headroom: a fixed unit of "app work" runs between usb_HandleEvents
 *   calls; its rate during a stream against its rate with USB idle is the
 *   share of the CPU an app keeps.
 * - Pool counts: free 32- and 64-byte blocks of usbdrvce's allocator, from
 *   the sym_freeList* params (fixed RAM addresses; see PROGRAM_SYMBOLS).
 */
#ifndef STREAM_H
#define STREAM_H

#include <stdbool.h>
#include <stdint.h>
#include <usbdrvce.h>

#include "usbtest.h"

#define STREAM_READY_REQUEST 0x13

static volatile uint8_t stream_ready;
static volatile bool stream_polled;
static bool stream_work;
static uint32_t stream_work_units, stream_handle_cycles;
static uint32_t stream_elapsed, stream_last;

/* Answers the ready request; true when setup was it. */
static bool stream_setup(const usb_control_setup_t *setup, usb_device_t host) {
    if (setup->bmRequestType == (USB_DEVICE_TO_HOST | USB_VENDOR_REQUEST) &&
        setup->bRequest == STREAM_READY_REQUEST && setup->wLength >= 1) {
        stream_polled = true;
        usb_ScheduleDefaultControlTransfer(host, setup, (void *)&stream_ready, NULL, NULL);
        return true;
    }
    return false;
}

/* Waits for the host's first ready poll; false after ms milliseconds. */
static bool stream_wait_host(unsigned ms) {
    usbtest_wait(&stream_polled, ms);
    return stream_polled;
}

static void stream_clock_start(void) {
    stream_elapsed = 0;
    stream_last = usbtest_now();
}

/* Adds the time since the last mark. */
static void stream_clock_mark(void) {
    uint32_t now = usbtest_now();
    stream_elapsed += now - stream_last;
    stream_last = now;
}

static volatile uint8_t stream_sink;

/* About 0.3 ms of work at 48 MHz (some 210 cycles an iteration), so the
 * unit, not usb_HandleEvents, sets the idle rate.  Much longer units starve
 * a device-role stream: usbdrvce moves one packet per FIFO interrupt, and
 * only inside usb_HandleEvents (a 2.6 ms unit broke a 64 KiB stream). */
static void __attribute__((noinline)) stream_work_unit(void) {
    for (unsigned i = 0; i < 64; i++) {
        stream_sink += (uint8_t)i;
    }
}

/* One round of a wait loop: usb_HandleEvents (timed), then a work unit when
 * param work is set. */
static usb_error_t stream_events(void) {
    uint32_t t0 = usbtest_now();
    usb_error_t error = usb_HandleEvents();
    stream_handle_cycles += usbtest_now() - t0;
    if (stream_work) {
        stream_work_unit();
        stream_work_units++;
    }
    return error;
}

/* Work units a second with USB idle (usb_HandleEvents between them, as in
 * a stream), over ms milliseconds. */
static uint32_t stream_idle_rate(unsigned ms) {
    uint32_t units = 0, start = usbtest_now(), elapsed;
    do {
        usb_HandleEvents();
        stream_work_unit();
        units++;
        elapsed = usbtest_now() - start;
    } while (elapsed < ms * 48000UL);
    return (uint32_t)((uint64_t)units * 48000000 / elapsed);
}

/* Permille of the idle work rate reached by units over cycles. */
static uint32_t stream_headroom_permille(uint32_t idle_rate, uint32_t units, uint32_t cycles) {
    if (!idle_rate || !cycles) {
        return 0;
    }
    return (uint32_t)((uint64_t)units * 48000000 / cycles * 1000 / idle_rate);
}

static uint32_t stream_permille(uint32_t part, uint32_t whole) {
    return (uint32_t)((uint64_t)part * 1000 / (whole ? whole : 1));
}

static uint32_t stream_bytes_per_second(uint32_t bytes, uint32_t cycles) {
    return (uint32_t)((uint64_t)bytes * 48000000 / (cycles ? cycles : 1));
}

/* Free blocks in a usbdrvce pool; list is a sym_freeList* address. */
static unsigned stream_pool_free(unsigned list) {
    unsigned n = 0;
    const uint8_t *p = *(const uint8_t **)list;
    while (!((unsigned)p & 1) && n < 4096) {
        p = *(const uint8_t *const *)p;
        n++;
    }
    return n;
}

#endif

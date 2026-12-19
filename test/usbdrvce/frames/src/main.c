/*
 * Picture stream, device role: 320x240 frames at 8 bits per pixel (76800
 * bytes), the PC and the calculator streaming them through usbdrvce as a
 * video player and a screen capture would.  The calculator is the device
 * (test_device.h: bulk OUT ep 2, bulk IN ep 1); the PC (pc_host.py frames)
 * or CEmu's scripted host is the host (_frames_script in scenarios.py).
 *
 * The LCD runs at 8 bpp with a grey palette and two frame buffers in screen
 * memory (lcd_Ram and lcd_Ram + 76800).  Nothing is printed while it does
 * (on hardware the log lines are drawn on the screen); results are reported
 * after the 16 bpp screen is back.
 *
 * Protocol, in order (param "frames" = N, default 3):
 *   1. PC -> calculator: after the ready answer (stream.h), the host sends N
 *      frames (it may send them as one transfer).  Frame f: bytes 0-3 are f
 *      (little endian), byte i is (i + (i >> 8) * 3 + f * 5) & 0xFF.  The
 *      calculator takes each into the buffer not shown, checks the header
 *      and every 61st byte, shows it, and queues the next frame into the
 *      other buffer.
 *   2. calculator -> PC: after the ready answer, the calculator sends N
 *      frames straight from screen memory, two transfers in flight: frame f
 *      is buffer f & 1, whose bytes 4.. are (i * 7 + (i >> 8) + b * 85) &
 *      0xFF for buffer b, with f in bytes 0-3.  Only the header changes per
 *      frame, as when capturing a screen.  The host checks every byte.
 *   3. vendor OUT 0x40/0x12: done.
 *
 * Param "work" 1 runs app work between usb_HandleEvents calls (stream.h).
 * The calculator's time is added per completed frame transfer.
 */
#include <stdio.h>
#include <string.h>
#include <sys/lcd.h>
#include <usbdrvce.h>

#include "usbtest.h"
#include "test_device.h"
#include "stream.h"

#define WIDTH 320
#define HEIGHT 240
#define FRAME (WIDTH * HEIGHT)
#define WAIT_MS 60000
#define LCD_BPP_MASK 0x0E
#define LCD_BPP8 0x06

static uint8_t *const buffer[2] = { (uint8_t *)lcd_Ram, (uint8_t *)lcd_Ram + FRAME };

static volatile bool configured, finished;

static usb_error_t handler(usb_event_t event, void *event_data, usb_callback_data_t *data) {
    (void)data;
    if (event == USB_HOST_CONFIGURE_EVENT) {
        configured = true;
    } else if (event == USB_DEFAULT_SETUP_EVENT) {
        const usb_control_setup_t *setup = event_data;
        usb_device_t host = usb_FindDevice(NULL, NULL, USB_SKIP_HUBS);
        if (stream_setup(setup, host)) {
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

static bool schedule(usb_endpoint_t ep, unsigned slot) {
    slot_done[slot] = false;
    return usb_ScheduleBulkTransfer(ep, buffer[slot], FRAME, slot_handler,
                                    (usb_transfer_data_t *)slot) == USB_SUCCESS;
}

static bool wait_slot(unsigned slot) {
    uint32_t start = usb_GetCycleCounter();
    while (!slot_done[slot]) {
        if (stream_events() != USB_SUCCESS || usbtest_ms_since(start) >= WAIT_MS) {
            return false;
        }
    }
    stream_clock_mark();
    return slot_status[slot] == USB_TRANSFER_COMPLETED && slot_length[slot] == FRAME;
}

static void set_header(uint8_t *frame, uint32_t f) {
    frame[0] = (uint8_t)f;
    frame[1] = (uint8_t)(f >> 8);
    frame[2] = (uint8_t)(f >> 16);
    frame[3] = 0;
}

/* Header and every 61st byte of PC -> calculator frame f. */
static bool frame_ok(const uint8_t *frame, uint32_t f) {
    if (frame[0] != (uint8_t)f || frame[1] != (uint8_t)(f >> 8) ||
        frame[2] != (uint8_t)(f >> 16) || frame[3]) {
        return false;
    }
    for (unsigned i = 4; i < FRAME; i += 61) {
        if (frame[i] != (uint8_t)(i + (i >> 8) * 3 + f * 5)) {
            return false;
        }
    }
    return true;
}

struct result {
    unsigned done, good;
    uint32_t cycles, handle_cycles, work_units;
    unsigned fail_frame;
    usb_transfer_status_t fail_status;
    size_t fail_length;
};

static void begin(struct result *r) {
    memset(r, 0, sizeof(*r));
    stream_handle_cycles = stream_work_units = 0;
    stream_clock_start();
}

static void end(struct result *r) {
    r->cycles = stream_elapsed;
    r->handle_cycles = stream_handle_cycles;
    r->work_units = stream_work_units;
}

static void fail(struct result *r, unsigned f, unsigned slot) {
    r->fail_frame = f;
    r->fail_status = slot_status[slot];
    r->fail_length = slot_length[slot];
}

/* PC -> calculator: one frame transfer at a time into the buffer not shown. */
static void receive_frames(usb_endpoint_t out, unsigned frames, struct result *r) {
    begin(r);
    r->fail_frame = frames;
    if (!schedule(out, 0)) {
        fail(r, 0, 0);
        return;
    }
    stream_ready = 1;
    for (unsigned f = 0; f < frames; f++) {
        unsigned slot = f & 1;
        if (!wait_slot(slot)) {
            fail(r, f, slot);
            break;
        }
        r->done++;
        lcd_UpBase = (uint24_t)buffer[slot];  /* show it, then refill the other */
        if (f + 1 < frames && !schedule(out, slot ^ 1)) {
            fail(r, f + 1, slot ^ 1);
            break;
        }
        if (frame_ok(buffer[slot], f)) {
            r->good++;
        }
    }
    stream_ready = 0;
    end(r);
}

/* calculator -> PC: both buffers in flight, only the header rewritten. */
static void send_frames(usb_endpoint_t in, unsigned frames, struct result *r) {
    unsigned f;
    for (unsigned b = 0; b < 2; b++) {
        uint8_t *p = buffer[b];
        for (unsigned i = 4; i < FRAME; i++) {
            p[i] = (uint8_t)(i * 7 + (i >> 8) + b * 85);
        }
    }
    begin(r);
    r->fail_frame = frames;
    for (f = 0; f < frames; f++) {
        unsigned slot = f & 1;
        if (f >= 2) {
            if (!wait_slot(slot)) {
                fail(r, f - 2, slot);
                break;
            }
            r->done++;
        }
        set_header(buffer[slot], f);
        if (!schedule(in, slot)) {
            fail(r, f, slot);
            break;
        }
        if (f == 1 || frames == 1) {
            stream_ready = 1;
        }
    }
    for (unsigned n = r->done; n < f; n++) {
        if (!wait_slot(n & 1)) {
            fail(r, n, n & 1);
            break;
        }
        r->done++;
    }
    r->good = r->done;
    stream_ready = 0;
    end(r);
}

static uint16_t saved_palette[256];

static void report(const char *dir, const struct result *r, unsigned frames, uint32_t idle_rate) {
    char name[48];
    if (r->fail_frame < frames) {
        NOTE("%s frame %u: status %02X, %u bytes", dir, r->fail_frame, (unsigned)r->fail_status,
             (unsigned)r->fail_length);
    }
    sprintf(name, "frames/%s_fps_x100", dir);
    METRIC_TOL(name, (uint32_t)((uint64_t)r->done * 4800000000ULL / (r->cycles ? r->cycles : 1)),
               "fps/100", "1.0");
    sprintf(name, "frames/%s_Bps", dir);
    METRIC_TOL(name, stream_bytes_per_second(r->done * (uint32_t)FRAME, r->cycles), "B/s", "1.0");
    sprintf(name, "frames/%s_handle_events_permille", dir);
    METRIC_TOL(name, stream_permille(r->handle_cycles, r->cycles), "permille", "1.0");
    if (stream_work) {
        sprintf(name, "frames/%s_headroom_permille", dir);
        METRIC_TOL(name, stream_headroom_permille(idle_rate, r->work_units, r->cycles),
                   "permille", "1.0");
    }
}

int main(void) {
    usb_error_t error;
    unsigned frames;
    uint32_t idle_rate = 0;
    struct result out_result, in_result;

    NOTE("start");
    frames = usbtest_param("frames", 3);
    stream_work = usbtest_param("work", 0);
    usbtest_stopwatch_start();
    error = usb_Init(handler, NULL, &standard, USB_DEFAULT_INIT_FLAGS);
    CHECK("frames.init", error == USB_SUCCESS, "usb_Init -> %d", error);
    if (stream_work) {
        idle_rate = stream_idle_rate(300);
        METRIC_TOL("frames/idle_work_per_s", idle_rate, "units/s", "1.0");
    }
    REQUEST("plug");
    usbtest_wait(&configured, WAIT_MS);
    CHECK("frames.configured", configured, "no HOST_CONFIGURE event");
    if (configured) {
        /* the host's own SET_CONFIGURATION is done (stream.h) */
        CHECK("frames.host_polled", stream_wait_host(WAIT_MS), "no ready poll");
    }
    if (configured) {
        usb_device_t host = usb_FindDevice(NULL, NULL, USB_SKIP_HUBS);
        usb_endpoint_t out = usb_GetDeviceEndpoint(host, USB_HOST_TO_DEVICE | 2);
        usb_endpoint_t in = usb_GetDeviceEndpoint(host, USB_DEVICE_TO_HOST | 1);
        uint24_t saved_control = lcd_Control;
        uint24_t saved_base = lcd_UpBase;

        /* 8 bpp, grey palette (1555), the first buffer shown. */
        memcpy(saved_palette, lcd_Palette, sizeof(saved_palette));
        for (unsigned i = 0; i < 256; i++) {
            uint16_t g = i >> 3;
            lcd_Palette[i] = (uint16_t)(g << 10 | g << 5 | g);
        }
        memset(buffer[0], 0, 2 * FRAME);
        lcd_UpBase = (uint24_t)buffer[0];
        lcd_Control = (saved_control & ~LCD_BPP_MASK) | LCD_BPP8;

        usbtest_profile(true, "frames_out");
        receive_frames(out, frames, &out_result);
        usbtest_profile(false, "frames_out");
        usbtest_profile(true, "frames_in");
        send_frames(in, frames, &in_result);
        usbtest_profile(false, "frames_in");
        usbtest_wait(&finished, 10000);

        /* Back to the OS screen before anything is printed. */
        lcd_Control = saved_control;
        lcd_UpBase = saved_base;
        memcpy(lcd_Palette, saved_palette, sizeof(saved_palette));
        memset(lcd_Ram, 0xFF, LCD_SIZE);

        CHECK("frames.out_intact", out_result.good == frames, "%u of %u frames intact (%u done)",
              out_result.good, frames, out_result.done);
        report("out", &out_result, frames, idle_rate);
        CHECK("frames.in_sent", in_result.done == frames, "%u of %u frames", in_result.done,
              frames);
        report("in", &in_result, frames, idle_rate);
        CHECK("frames.host_finished", finished, "no done request");
    }
    usbtest_pump(100);
    usb_Cleanup();
    DONE();
    return 0;
}

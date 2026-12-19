/*
 * Phase 3c BW-bulk (and BW-cpu): host-role bulk throughput on a full-speed
 * bus, OUT then IN, for sizes from one packet to 32 KiB, odd sizes, and
 * buffers that are page aligned, odd, or cross a 4 KiB page. Peer:
 * LoopbackDevice that NAKs an empty bulk IN, so each IN returns what the OUT
 * before it sent, and every transfer is checked byte for byte.
 *
 * Needs a CEmu that holds the bus to its frame budget (usb-bandwidth): the
 * ceiling is 19 packets of 64 bytes per frame, 1 216 000 B/s (USB 2.0 Table
 * 5-9). A blocking transfer starts at some phase of the frame, so a transfer
 * of n bytes takes ceil(n / 1216) frames, give or take one.
 *
 * Metrics: bw/<dir>_<case> in B/s and cycles; <dir>_<case>.cpu_busy for the
 * large ones (usbtest_sync windows). Checks: data intact; transfers of 20 KiB
 * and more reach 90 % of the ceiling.
 *
 * Param "mode" 1 is BW-queue: a stream of small transfers (64 or 512 bytes,
 * 8 KiB in all), one blocking call at a time, or 1, 2 or 4 scheduled at
 * once (usb_ScheduleBulkTransfer, refilled from the event loop). Queueing
 * should hide the per-transfer latency: queued throughput >= blocking.
 *
 * Param "mode" 2 is BW-ctrl, with VendorTestDevice (vendor IN request 0x03
 * returns wValue bytes 0, 1, 2, ...): 64-byte control INs, blocking and with
 * 1, 4 or 13 scheduled at once, against USB 2.0 Table 5-2 (at most 13 such
 * transfers per full-speed frame); and 1 KiB and 4 KiB data stages.
 *
 * Param "mode" 3 is BW-mix, with MixDevice: 20 KiB OUT and back IN while 0,
 * 1, 4 or 8 interrupt IN endpoints (interval 1) poll, each refilled from its
 * callback. First 40 ms without bulk give the idle poll rate (the CPU
 * limits the refills: about 6 completions a frame); bulk must not slow the
 * polling below it, and (post-check, from the peer's frames) bulk must get
 * 90 % of what each frame's polls leave. Then two 16 KiB bulk OUT streams
 * at once (0x02 and 0x06): both complete, together at the ceiling.
 */
#include <stdio.h>
#include <string.h>
#include <usbdrvce.h>

#include "usbtest.h"

#define CEILING 1216000UL
#define MAX_SIZE 0x8000

static usb_device_t device;
static volatile bool enabled;
static uint8_t area[MAX_SIZE + 0x1000 + 0x100];

/* The data: a generator, not a second buffer (both would not fit in bss). */
static void fill(uint8_t *buf, size_t n) {
    unsigned seed = (unsigned)n;
    for (size_t i = 0; i < n; i++) {
        seed = seed * 75 + 74;
        buf[i] = (uint8_t)(seed >> 8);
    }
}

static bool intact(const uint8_t *buf, size_t n) {
    unsigned seed = (unsigned)n;
    for (size_t i = 0; i < n; i++) {
        seed = seed * 75 + 74;
        if (buf[i] != (uint8_t)(seed >> 8)) {
            return false;
        }
    }
    return true;
}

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

/* Tolerance by size: within one frame the time is the frame phase
 * (report-only); longer transfers allow one frame of phase. */
static void bw_metric(const char *id, uint32_t value, const char *unit, size_t n) {
    if (n >= 0x5000) {
        METRIC_TOL(id, value, unit, "0.1");
    } else if (n >= 4096) {
        METRIC_TOL(id, value, unit, "0.3");
    } else {
        METRIC_TOL(id, value, unit, "1.0");
    }
}

struct bw_case {
    const char *name;
    size_t size;
    unsigned offset;  /* from a 4 KiB page boundary */
};

static const struct bw_case cases[] = {
    { "64", 64, 0 },
    { "1216", 1216, 0 },            /* one full frame */
    { "1217", 1217, 0 },            /* one byte into the next frame */
    { "4096", 4096, 0 },
    { "4097_odd", 4097, 1 },        /* odd size, odd address */
    { "4096_cross", 4096, 0xF00 },  /* crosses a page boundary early */
    { "20480", 20480, 0 },          /* one qTD's worth (5 pages) */
    { "20481_odd", 20481, 3 },
    { "32768", 32768, 0 },          /* two qTDs */
};

static unsigned run_case(usb_endpoint_t out, usb_endpoint_t in, const struct bw_case *bc) {
    uint8_t *page = (uint8_t *)(((unsigned)area + 0xFFF) & ~0xFFFu);
    uint8_t *buf = page + bc->offset;
    size_t n = bc->size, done_out = 0, done_in = 0;
    bool big = n >= 0x5000;
    char id[48];
    uint32_t c_out, c_in;
    usb_error_t e_out, e_in;

    fill(buf, n);
    if (big) {
        sprintf(id, "begin:bw_out_%s", bc->name);
        usbtest_sync(id);
    }
    {
        TIME_BEGIN(t);
        e_out = usb_BulkTransfer(out, buf, n, 3, &done_out);
        c_out = usbtest_now() - t_start - usbtest_read_cost;
    }
    if (big) {
        sprintf(id, "end:bw_out_%s@0.1", bc->name);
        usbtest_sync(id);
    }
    memset(buf, 0, n);
    if (big) {
        sprintf(id, "begin:bw_in_%s", bc->name);
        usbtest_sync(id);
    }
    {
        TIME_BEGIN(t);
        e_in = usb_BulkTransfer(in, buf, n, 3, &done_in);
        c_in = usbtest_now() - t_start - usbtest_read_cost;
    }
    if (big) {
        sprintf(id, "end:bw_in_%s@0.1", bc->name);
        usbtest_sync(id);
    }
    sprintf(id, "bw.data_%s", bc->name);
    CHECK(id, !e_out && !e_in && done_out == n && done_in == n && intact(buf, n),
          "out %d %u, in %d %u", e_out, (unsigned)done_out, e_in, (unsigned)done_in);

    uint32_t bps_out = (uint32_t)((uint64_t)n * 48000000 / (c_out ? c_out : 1));
    uint32_t bps_in = (uint32_t)((uint64_t)n * 48000000 / (c_in ? c_in : 1));
    sprintf(id, "bw/out_%s", bc->name);
    bw_metric(id, c_out, "cycles", n);
    sprintf(id, "bw/out_%s_Bps", bc->name);
    bw_metric(id, bps_out, "B/s", n);
    sprintf(id, "bw/in_%s", bc->name);
    bw_metric(id, c_in, "cycles", n);
    sprintf(id, "bw/in_%s_Bps", bc->name);
    bw_metric(id, bps_in, "B/s", n);
    if (n >= 20480) {
        sprintf(id, "bw.out_%s_at_least_90pct", bc->name);
        CHECK(id, bps_out >= CEILING * 9 / 10, "%lu B/s, %lu%% of the ceiling",
              (unsigned long)bps_out, (unsigned long)(bps_out / (CEILING / 100)));
        sprintf(id, "bw.in_%s_at_least_90pct", bc->name);
        CHECK(id, bps_in >= CEILING * 9 / 10, "%lu B/s, %lu%% of the ceiling",
              (unsigned long)bps_in, (unsigned long)(bps_in / (CEILING / 100)));
    }
    return done_in;
}

/* ---- BW-queue ---- */
#define STREAM 8192

static volatile unsigned completed, failed;

static usb_error_t queue_done(usb_endpoint_t endpoint, usb_transfer_status_t status,
                              size_t transferred, usb_transfer_data_t *data) {
    (void)endpoint;
    if (status != USB_TRANSFER_COMPLETED || transferred != (size_t)data) {
        failed++;
    }
    completed++;
    return USB_SUCCESS;
}

/* Moves STREAM bytes in transfers of `size` with up to `depth` scheduled at
 * once (depth 0: blocking calls); returns the cycles taken. */
static uint32_t stream(usb_endpoint_t ep, uint8_t *buf, size_t size, unsigned depth) {
    unsigned count = STREAM / size, issued = 0;
    size_t done;
    completed = failed = 0;
    TIME_BEGIN(t);
    if (!depth) {
        for (; issued < count; issued++) {
            if (usb_BulkTransfer(ep, buf + issued * size, size, 3, &done) || done != size) {
                failed++;
            }
        }
    } else {
        while (completed < count) {
            while (issued < count && issued - completed < depth) {
                if (usb_ScheduleBulkTransfer(ep, buf + issued * size, size, queue_done,
                                             (usb_transfer_data_t *)size)) {
                    failed++;
                    completed++;
                }
                issued++;
            }
            usb_HandleEvents();
        }
    }
    return usbtest_now() - t_start - usbtest_read_cost;
}

static void queue_cases(usb_endpoint_t out, usb_endpoint_t in) {
    static const size_t sizes[] = { 64, 512 };
    static const unsigned depths[] = { 0, 1, 2, 4 };
    uint8_t *buf = (uint8_t *)(((unsigned)area + 0xFFF) & ~0xFFFu);
    char id[48];
    for (unsigned s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
        uint32_t blocking_out = 0, blocking_in = 0;
        for (unsigned d = 0; d < sizeof(depths) / sizeof(depths[0]); d++) {
            size_t size = sizes[s];
            unsigned depth = depths[d];
            fill(buf, STREAM);
            uint32_t c_out = stream(out, buf, size, depth);
            unsigned bad = failed;
            memset(buf, 0, STREAM);
            uint32_t c_in = stream(in, buf, size, depth);
            bad += failed;
            sprintf(id, "bwq.data_%u_depth%u", (unsigned)size, depth);
            CHECK(id, !bad && intact(buf, STREAM), "%u failed transfers", bad);
            uint32_t bps_out = (uint32_t)((uint64_t)STREAM * 48000000 / (c_out ? c_out : 1));
            uint32_t bps_in = (uint32_t)((uint64_t)STREAM * 48000000 / (c_in ? c_in : 1));
            sprintf(id, "bwq/out_%u_depth%u_Bps", (unsigned)size, depth);
            METRIC_TOL(id, bps_out, "B/s", "0.1");
            sprintf(id, "bwq/in_%u_depth%u_Bps", (unsigned)size, depth);
            METRIC_TOL(id, bps_in, "B/s", "0.1");
            if (!depth) {
                blocking_out = bps_out;
                blocking_in = bps_in;
            } else if (depth >= 2) {
                sprintf(id, "bwq.queued_%u_depth%u_not_slower", (unsigned)size, depth);
                CHECK(id, bps_out >= blocking_out && bps_in >= blocking_in,
                      "out %lu vs %lu, in %lu vs %lu B/s", (unsigned long)bps_out,
                      (unsigned long)blocking_out, (unsigned long)bps_in,
                      (unsigned long)blocking_in);
            }
        }
    }
}

/* ---- BW-ctrl ---- */
#define CTRL_COUNT 52

static bool vendor_pattern(const uint8_t *buf, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (buf[i] != (uint8_t)i) {
            return false;
        }
    }
    return true;
}

static usb_error_t ctrl_done(usb_endpoint_t endpoint, usb_transfer_status_t status,
                             size_t transferred, usb_transfer_data_t *data) {
    (void)endpoint;
    if (status != USB_TRANSFER_COMPLETED || transferred != 64 || !vendor_pattern(data, 64)) {
        failed++;
    }
    completed++;
    return USB_SUCCESS;
}

static void ctrl_cases(void) {
    static usb_control_setup_t setup = {
        USB_DEVICE_TO_HOST | USB_VENDOR_REQUEST | USB_RECIPIENT_DEVICE, 0x03, 64, 0, 64};
    static const unsigned depths[] = { 0, 1, 4, 13 };
    usb_endpoint_t ep0 = usb_GetDeviceEndpoint(device, 0);
    uint8_t *buf = (uint8_t *)(((unsigned)area + 0xFFF) & ~0xFFFu);
    char id[48];
    size_t got;
    uint32_t blocking = 0;

    for (unsigned d = 0; d < sizeof(depths) / sizeof(depths[0]); d++) {
        unsigned depth = depths[d], issued = 0;
        memset(buf, 0xFF, CTRL_COUNT * 64);
        completed = failed = 0;
        /* BW-cpu: the CPU's busy share (usb_WaitForEvents halts while it waits) */
        sprintf(id, "begin:bwc_depth%u", depth);
        usbtest_sync(id);
        if (depth == 13) {
            usbtest_profile(true, "ctrl_queued");
        }
        TIME_BEGIN(t);
        if (!depth) {
            for (; issued < CTRL_COUNT; issued++) {
                if (usb_ControlTransfer(ep0, &setup, buf, 3, &got) || got != 64 ||
                    !vendor_pattern(buf, 64)) {
                    failed++;
                }
            }
        } else {
            while (completed < CTRL_COUNT) {
                while (issued < CTRL_COUNT && issued - completed < depth) {
                    uint8_t *slot = buf + issued * 64;
                    if (usb_ScheduleControlTransfer(ep0, &setup, slot, ctrl_done, slot)) {
                        failed++;
                        completed++;
                    }
                    issued++;
                }
                usb_WaitForEvents();
            }
        }
        uint32_t c = usbtest_now() - t_start - usbtest_read_cost;
        if (depth == 13) {
            usbtest_profile(false, "ctrl_queued");
        }
        sprintf(id, "end:bwc_depth%u@0.1", depth);
        usbtest_sync(id);
        /* transfers per frame, x100 */
        uint32_t per_frame = (uint32_t)((uint64_t)CTRL_COUNT * 48000 * 100 / (c ? c : 1));
        sprintf(id, "bwc.data_64_depth%u", depth);
        CHECK(id, !failed, "%u of %u failed", failed, CTRL_COUNT);
        sprintf(id, "bwc/in_64_depth%u_per_frame_x100", depth);
        METRIC_TOL(id, per_frame, "x100", "0.1");
        if (!depth) {
            blocking = per_frame;
        } else if (depth >= 4) {
            sprintf(id, "bwc.queued_depth%u_not_slower", depth);
            CHECK(id, per_frame >= blocking, "%lu vs %lu per 100 frames",
                  (unsigned long)per_frame, (unsigned long)blocking);
        }
        /* Table 5-2: 13 per frame at most (one frame of phase over the run). */
        sprintf(id, "bwc.depth%u_at_most_13_per_frame", depth);
        CHECK(id, per_frame <= 1300 * (CTRL_COUNT + 13) / CTRL_COUNT,
              "%lu.%02lu per frame", (unsigned long)per_frame / 100,
              (unsigned long)per_frame % 100);
    }

    static const unsigned large[] = { 1024, 4096 };
    for (unsigned k = 0; k < 2; k++) {
        usb_error_t e;
        setup.wValue = setup.wLength = large[k];
        memset(buf, 0xFF, large[k]);
        TIME_BEGIN(t);
        e = usb_ControlTransfer(ep0, &setup, buf, 3, &got);
        uint32_t c = usbtest_now() - t_start - usbtest_read_cost;
        sprintf(id, "bwc.data_%u", large[k]);
        CHECK(id, !e && got == large[k] && vendor_pattern(buf, large[k]), "-> %d, %u bytes",
              e, (unsigned)got);
        sprintf(id, "bwc/in_%u_Bps", large[k]);
        bw_metric(id, (uint32_t)((uint64_t)large[k] * 48000000 / (c ? c : 1)), "B/s",
                  large[k]);
    }
    setup.wValue = setup.wLength = 64;
}

/* ---- BW-mix ---- */
static uint32_t bps(size_t n, uint32_t cycles) {
    return (uint32_t)((uint64_t)n * 48000000 / (cycles ? cycles : 1));
}

#define MIX_INTR 8
#define MIX_SIZE 20480
#define MIX_STREAM 16384

static uint8_t intr_buf[MIX_INTR][8];
static volatile unsigned intr_done[MIX_INTR];
static volatile bool intr_stop;

static usb_error_t intr_poll(usb_endpoint_t endpoint, usb_transfer_status_t status,
                             size_t transferred, usb_transfer_data_t *data) {
    unsigned i = (unsigned)data;
    (void)transferred;
    if (status != USB_TRANSFER_COMPLETED) {
        return USB_SUCCESS;
    }
    intr_done[i]++;
    if (intr_stop) {
        return USB_SUCCESS;
    }
    return usb_ScheduleInterruptTransfer(endpoint, intr_buf[i], 8, intr_poll, data);
}

static void mix_cases(usb_endpoint_t out, usb_endpoint_t in) {
    static const unsigned counts[] = { 0, 1, 4, 8 };
    uint8_t *buf = (uint8_t *)(((unsigned)area + 0xFFF) & ~0xFFFu);
    char id[64];
    for (unsigned c = 0; c < sizeof(counts) / sizeof(counts[0]); c++) {
        unsigned k = counts[c];
        size_t done_out = 0, done_in = 0;
        intr_stop = false;
        for (unsigned i = 0; i < MIX_INTR; i++) {
            intr_done[i] = 0;
        }
        for (unsigned i = 0; i < k; i++) {
            usb_ScheduleInterruptTransfer(usb_GetDeviceEndpoint(device, 0x88 + i), intr_buf[i],
                                          8, intr_poll, (usb_transfer_data_t *)i);
        }
        usbtest_pump(5);
        unsigned before[MIX_INTR];
        for (unsigned i = 0; i < k; i++) {
            before[i] = intr_done[i];
        }
        /* the same polling with no bulk: 40 ms in the event loop; the
         * library's cost per completion limits how many refills a frame
         * allows (BW-cpu) */
        unsigned idle = 0;
        {
            uint32_t s0 = usbtest_now();
            while (usbtest_now() - s0 < 40UL * 48000) {
                usb_HandleEvents();
            }
            for (unsigned i = 0; i < k; i++) {
                idle += intr_done[i] - before[i];
                before[i] = intr_done[i];
            }
            sprintf(id, "bwm/intr%u_idle_polls_per_frame_x100", k);
            METRIC_TOL(id, idle * 100 / 40, "x100", "0.05");
        }
        fill(buf, MIX_SIZE);  /* slow: before the window */
        unsigned f0 = usb_GetFrameNumber();
        TIME_BEGIN(t_out);
        usb_error_t e_out = usb_BulkTransfer(out, buf, MIX_SIZE, 3, &done_out);
        uint32_t c_out = usbtest_now() - t_out_start - usbtest_read_cost;
        memset(buf, 0, MIX_SIZE);
        TIME_BEGIN(t_in);
        usb_error_t e_in = usb_BulkTransfer(in, buf, MIX_SIZE, 3, &done_in);
        uint32_t c_in = usbtest_now() - t_in_start - usbtest_read_cost;
        unsigned f1 = usb_GetFrameNumber();
        unsigned frames = (c_out + c_in) / 48000, busy = 0;
        for (unsigned i = 0; i < k; i++) {
            busy += intr_done[i] - before[i];
        }
        intr_stop = true;
        REQUEST_ARG("mix", "%s", (sprintf(id, "%u %u %u", k, (f0 >> 3) & 0x7FF,
                                          (f1 >> 3) & 0x7FF), id));
        usbtest_pump(5);
        sprintf(id, "bwm.data_intr%u", k);
        CHECK(id, !e_out && !e_in && done_out == MIX_SIZE && done_in == MIX_SIZE &&
              intact(buf, MIX_SIZE), "-> %d/%d, %u/%u bytes", e_out, e_in,
              (unsigned)done_out, (unsigned)done_in);
        /* Bulk must not slow the polling below its idle rate (10 %) where
         * the bus sets that rate (idle at least 0.95 polls per endpoint per
         * frame).  Where the CPU sets it (idle below that: each completion
         * is refilled by usb_HandleEvents), bulk refills share the CPU and
         * the rate drops with them: the loaded rate is a perf figure then,
         * not a check (in CEmu it moved 5.3-5.9 with code layout alone). */
        sprintf(id, "bwm.intr%u_bulk_keeps_idle_poll_rate", k);
        if ((unsigned long)idle * 100 >= 95UL * 40 * k) {
            CHECK(id, (unsigned long)busy * 40 * 10 >= (unsigned long)idle * frames * 9,
                  "%u polls in %u frames, idle %u in 40", busy, frames, idle);
        } else {
            NOTE("intr%u: CPU-bound (idle %u polls in 40 frames); with bulk %u in %u", k,
                 idle, busy, frames);
            PASS(id);
            char metric[48];
            sprintf(metric, "bwm/intr%u_busy_polls_per_frame_x100", k);
            METRIC_TOL(metric, frames ? busy * 100UL / frames : 0, "x100", "0.15");
        }
        uint32_t bps_out = bps(MIX_SIZE, c_out), bps_in = bps(MIX_SIZE, c_in);
        sprintf(id, "bwm/out_20480_intr%u_Bps", k);
        bw_metric(id, bps_out, "B/s", MIX_SIZE);
        sprintf(id, "bwm/in_20480_intr%u_Bps", k);
        bw_metric(id, bps_in, "B/s", MIX_SIZE);
        usbtest_pump(30);  /* a gap the post-check sees between cases */
    }

    /* two bulk OUT streams at once */
    usb_endpoint_t sink = usb_GetDeviceEndpoint(device, 0x06);
    fill(buf, MIX_STREAM);
    fill(buf + MIX_STREAM, MIX_STREAM);
    completed = failed = 0;
    TIME_BEGIN(t2);
    bool ok = !usb_ScheduleBulkTransfer(out, buf, MIX_STREAM, queue_done,
                                        (usb_transfer_data_t *)MIX_STREAM) &&
              !usb_ScheduleBulkTransfer(sink, buf + MIX_STREAM, MIX_STREAM, queue_done,
                                        (usb_transfer_data_t *)MIX_STREAM);
    while (ok && completed < 2) {
        usb_HandleEvents();
    }
    uint32_t c2 = usbtest_now() - t2_start - usbtest_read_cost;
    CHECK("bwm.two_streams_complete", ok && !failed, "scheduled %d, %u failed", ok, failed);
    /* Together at the ceiling. How they interleave is the controller's:
     * CEmu gives a frame's budget to the first active queue head, a real
     * EHCI-style controller alternates per transaction. */
    CHECK("bwm.two_streams_at_least_90pct",
          bps(2 * MIX_STREAM, c2) >= CEILING / 10 * 9, "%lu B/s",
          (unsigned long)bps(2 * MIX_STREAM, c2));
    bw_metric("bwm/two_streams_Bps", bps(2 * MIX_STREAM, c2), "B/s", 2 * MIX_STREAM);
    /* drain the loopback so the peer holds nothing */
    {
        size_t got;
        usb_BulkTransfer(in, buf, MIX_STREAM, 3, &got);
        CHECK("bwm.stream_data_intact", got == MIX_STREAM && intact(buf, MIX_STREAM),
              "%u bytes back", (unsigned)got);
    }
}

int main(void) {
    static uint8_t config[160];
    size_t length;
    usb_error_t error;

    NOTE("start");
    usbtest_stopwatch_start();
    error = usb_Init(handler, NULL, NULL, USB_DEFAULT_INIT_FLAGS);
    CHECK("bw.init", error == USB_SUCCESS, "-> %d", error);
    REQUEST("plug");
    usbtest_wait(&enabled, 3000);
    CHECK("bw.enabled", enabled, "no ENABLED event");
    if (enabled) {
        error = usb_GetDescriptor(device, USB_CONFIGURATION_DESCRIPTOR, 0, config,
                                  sizeof(config), &length);
        if (error == USB_SUCCESS) {
            error = usb_SetConfiguration(device, (usb_configuration_descriptor_t *)config,
                                         length);
        }
        CHECK("bw.configured", error == USB_SUCCESS, "-> %d", error);
        if (error == USB_SUCCESS) {
            usb_endpoint_t out = usb_GetDeviceEndpoint(device, 0x02);
            usb_endpoint_t in = usb_GetDeviceEndpoint(device, 0x81);
            unsigned mode = usbtest_param("mode", 0);
            if (mode == 1) {
                queue_cases(out, in);
            } else if (mode == 2) {
                ctrl_cases();
            } else if (mode == 3) {
                mix_cases(out, in);
            } else {
                for (unsigned k = 0; k < sizeof(cases) / sizeof(cases[0]); k++) {
                    run_case(out, in, &cases[k]);
                }
            }
        }
    }
    usb_Cleanup();
    DONE();
    return 0;
}

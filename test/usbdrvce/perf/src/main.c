/*
 * Phase 3b: timing and cost of the library on master (plan rows P-init,
 * P-enum, P-ctrl, P-bulk, P-events, P-mem stack and heap). Peer: LoopbackDevice that NAKs
 * an empty bulk IN. Every value is a METRIC line. The scenario's post check
 * adds the bus-side timings (reset pulse, recovery, SET_ADDRESS recovery).
 *
 * Param "enum_only" stops after enumeration, and "cpu6" runs at 6 MHz (the
 * perf-6mhz and perf-flash10 scenarios, for the reset timing of B5/R8).
 *
 * Bus time: CEmu (branch usb-bandwidth, Phase 3c BW-model) holds the bus to
 * its per-frame budget, so a bulk transfer takes as many frames as its
 * packets need (19 of 64 bytes per full-speed frame); the peer itself answers
 * at once. Metrics bound to the frame phase (control round trips, bulk
 * transfers up to one frame, plug timing) are report-only (tolerance 1.0:
 * only a doubling fails --perf); longer bulk transfers allow one frame of
 * phase (their tolerance is set in perf-baseline.json: 0.3 for 4 KiB, 4
 * frames; 0.1 for 20-21 KiB, 17-18 frames). The library's own costs (init,
 * cleanup, idle calls, schedule_call, set_configuration, stack) must match
 * exactly, except cleanup with a device (0.001: what is left to tear down
 * varies by a few dozen cycles with when the last transfers ended).
 */
#include <stdio.h>
#include <string.h>
#include <sys/power.h>
#include <intce.h>
#include <usbdrvce.h>

#include "usbtest.h"

/* Timer 2 counts CPU cycles: 48000 per ms, or 6000 with "cpu6". The library
 * itself assumes 48 MHz for its delays (F7), but these figures are real time. */
static uint32_t cycles_per_ms = 48000UL;

static usb_device_t device;
static volatile bool enabled, async_done;
static volatile uint32_t t_connected, t_enabled;
static uint8_t buffer[0x6000];

static usb_error_t handler(usb_event_t event, void *event_data, usb_callback_data_t *data) {
    (void)data;
    if (event == USB_DEVICE_CONNECTED_EVENT) {
        t_connected = usbtest_now();
        usb_ResetDevice(event_data);
    } else if (event == USB_DEVICE_ENABLED_EVENT) {
        t_enabled = usbtest_now();
        device = event_data;
        enabled = true;
    }
    return USB_SUCCESS;
}

static usb_error_t async_callback(usb_endpoint_t endpoint, usb_transfer_status_t status,
                                  size_t transferred, usb_transfer_data_t *data) {
    (void)endpoint; (void)status; (void)transferred; (void)data;
    async_done = true;
    return USB_SUCCESS;
}

/* Stack depth: paint below the current stack pointer, run, find the lowest
 * byte touched. */
#define PAINT_BYTES 2048
static uint8_t *paint_low;

static void __attribute__((noinline)) stack_paint(void) {
    uint8_t here;
    paint_low = &here - PAINT_BYTES;
    memset(paint_low, 0xA5, PAINT_BYTES - 64);
}

static unsigned stack_used(const uint8_t *top) {
    const uint8_t *p = paint_low;
    while (p < top && *p == 0xA5) {
        p++;
    }
    return (unsigned)(top - p);
}

/* P-mem heap: the library allocates from two pools of fixed blocks, each a
 * free list whose end is marked by bit 0 (usb_Init.initFreeList): 32-byte
 * blocks (devices, endpoints' transfer descriptors, ...) and 64-byte blocks
 * aligned to 256 (endpoints). The runner passes the lists' RAM addresses
 * from usbdrvce.o ("sym_" params); 0 means unknown and skips the metrics. */
static unsigned free_list32, free_list64;

static unsigned pool_free(unsigned list) {
    unsigned n = 0;
    const uint8_t *p = *(const uint8_t **)list;
    while (!((unsigned)p & 1) && n < 4096) {
        p = *(const uint8_t *const *)p;
        n++;
    }
    return n;
}

/* Blocks taken since the snapshot "before" (32-byte, then 64-byte). */
struct pools { unsigned b32, b64; };

static struct pools pools_now(void) {
    struct pools p = { pool_free(free_list32), pool_free(free_list64) };
    return p;
}

/* Snapshots, kept out of main's frame so the stack metrics stay comparable. */
static struct pools heap_idle, heap_enumerated;

static void __attribute__((noinline)) heap_snapshot(struct pools *p) {
    *p = pools_now();
}

static void heap_metric(const char *what, struct pools before, struct pools after) {
    char id[48];
    unsigned b32 = before.b32 - after.b32, b64 = before.b64 - after.b64;
    sprintf(id, "mem/heap_%s_blocks32", what);
    METRIC(id, b32, "blocks");
    sprintf(id, "mem/heap_%s_blocks64", what);
    METRIC(id, b64, "blocks");
    sprintf(id, "mem/heap_%s_bytes", what);
    METRIC(id, b32 * 32 + b64 * 64, "bytes");
}

/* Pending transfers: a bulk IN the peer NAKs (nothing to echo) holds its
 * descriptors until an OUT gives it data. */
static void heap_transfers(void) {
    static const size_t sizes[] = { 64, 0x5400 };
    usb_endpoint_t out = usb_GetDeviceEndpoint(device, 0x02);
    usb_endpoint_t in = usb_GetDeviceEndpoint(device, 0x81);
    size_t done;
    for (unsigned k = 0; k < sizeof(sizes) / sizeof(sizes[0]); k++) {
        size_t n = sizes[k];
        char what[24];
        struct pools before = pools_now();
        async_done = false;
        usb_ScheduleBulkTransfer(in, buffer, n, async_callback, NULL);
        sprintf(what, "pending_in_%u", (unsigned)n);
        heap_metric(what, before, pools_now());
        usb_BulkTransfer(out, buffer, n, 3, &done);
        usbtest_wait(&async_done, 1000);
        CHECK(k == 0 ? "perf.heap_in_64_done" : "perf.heap_in_21504_done", async_done,
              "pending IN never completed");
        /* Completed and retired: everything is back. */
        heap_metric(k == 0 ? "after_in_64" : "after_in_21504", before, pools_now());
    }
}

static void __attribute__((noinline)) heap_start(void) {
    free_list32 = usbtest_param("sym_freeList32Align32", 0);
    free_list64 = usbtest_param("sym_freeList64Align256", 0);
    if (free_list32) {
        heap_snapshot(&heap_idle);
        METRIC("mem/heap_free_blocks32", heap_idle.b32, "blocks");
        METRIC("mem/heap_free_blocks64", heap_idle.b64, "blocks");
    }
}

static void __attribute__((noinline)) heap_device(void) {
    if (free_list32) {
        heap_snapshot(&heap_enumerated);
        heap_metric("device", heap_idle, heap_enumerated);  /* the device and its endpoint 0 */
    }
}

static void __attribute__((noinline)) heap_configured(void) {
    if (free_list32) {
        heap_metric("set_configuration", heap_enumerated, pools_now());  /* bulk 0x02, 0x81 */
    }
}

static uint32_t ms_x100(uint32_t cycles) {
    return cycles * 100 / cycles_per_ms;
}

static void control_costs(void) {
    static const usb_control_setup_t get_status = {
        USB_DEVICE_TO_HOST | USB_STANDARD_REQUEST | USB_RECIPIENT_DEVICE, 0, 0, 0, 2};
    static const usb_control_setup_t get_device8 = {
        USB_DEVICE_TO_HOST | USB_STANDARD_REQUEST | USB_RECIPIENT_DEVICE, 6, 0x0100, 0, 8};
    static const usb_control_setup_t set_config = {
        USB_HOST_TO_DEVICE | USB_STANDARD_REQUEST | USB_RECIPIENT_DEVICE, 9, 1, 0, 0};
    size_t got;
    {
        TIME_BEGIN(t);
        usb_DefaultControlTransfer(device, &set_config, NULL, 3, &got);
        uint32_t c = usbtest_now() - t_start - usbtest_read_cost;
        METRIC_TOL("ctrl/no_data_blocking", c, "cycles", "1.0");
    }
    {
        TIME_BEGIN(t);
        usb_DefaultControlTransfer(device, &get_status, buffer, 3, &got);
        uint32_t c = usbtest_now() - t_start - usbtest_read_cost;
        METRIC_TOL("ctrl/in_2_blocking", c, "cycles", "1.0");
    }
    {
        TIME_BEGIN(t);
        usb_DefaultControlTransfer(device, &get_device8, buffer, 3, &got);
        uint32_t c = usbtest_now() - t_start - usbtest_read_cost;
        METRIC_TOL("ctrl/in_8_blocking", c, "cycles", "1.0");
    }
    {
        async_done = false;
        TIME_BEGIN(t);
        usb_ScheduleDefaultControlTransfer(device, &get_device8, buffer, async_callback, NULL);
        while (!async_done) {
            usb_HandleEvents();
        }
        uint32_t c = usbtest_now() - t_start - usbtest_read_cost;
        METRIC_TOL("ctrl/in_8_scheduled", c, "cycles", "1.0");
    }
    {
        /* Library cost alone: schedule, then the callback, with no waiting. */
        TIME_BEGIN(t);
        async_done = false;
        usb_ScheduleDefaultControlTransfer(device, &get_device8, buffer, async_callback, NULL);
        TIME_END(t, "ctrl/schedule_call");
        while (!async_done) {
            usb_HandleEvents();
        }
    }
}

static void bulk_costs(void) {
    static const size_t sizes[] = { 64, 512, 4096, 0x5000, 0x5400 };
    usb_endpoint_t out = usb_GetDeviceEndpoint(device, 0x02);
    usb_endpoint_t in = usb_GetDeviceEndpoint(device, 0x81);
    char id[40];
    size_t done;
    for (unsigned k = 0; k < sizeof(sizes) / sizeof(sizes[0]); k++) {
        size_t n = sizes[k];
        uint32_t c;
        memset(buffer, (int)k, n);
        sprintf(id, "begin:bulk_out_%u", (unsigned)n);
        usbtest_sync(id);
        {
            TIME_BEGIN(t);
            usb_BulkTransfer(out, buffer, n, 3, &done);
            c = usbtest_now() - t_start - usbtest_read_cost;
        }
        sprintf(id, "end:bulk_out_%u@0.25", (unsigned)n);
        usbtest_sync(id);
        sprintf(id, "bulk/out_%u", (unsigned)n);
        METRIC_TOL(id, c, "cycles", "1.0");
        sprintf(id, "bulk/out_%u_Bps", (unsigned)n);
        METRIC_TOL(id, (uint32_t)((uint64_t)n * 48000000 / (c ? c : 1)), "B/s", "1.0");

        sprintf(id, "begin:bulk_in_%u", (unsigned)n);
        usbtest_sync(id);
        {
            TIME_BEGIN(t);
            usb_BulkTransfer(in, buffer, n, 3, &done);
            c = usbtest_now() - t_start - usbtest_read_cost;
        }
        sprintf(id, "end:bulk_in_%u@0.25", (unsigned)n);
        usbtest_sync(id);
        CHECK(k == 0 ? "perf.bulk_in_64" : k == 1 ? "perf.bulk_in_512" : k == 2 ? "perf.bulk_in_4096"
              : k == 3 ? "perf.bulk_in_20480" : "perf.bulk_in_21504",
              done == n, "%u of %u bytes", (unsigned)done, (unsigned)n);
        sprintf(id, "bulk/in_%u", (unsigned)n);
        METRIC_TOL(id, c, "cycles", "1.0");
        sprintf(id, "bulk/in_%u_Bps", (unsigned)n);
        METRIC_TOL(id, (uint32_t)((uint64_t)n * 48000000 / (c ? c : 1)), "B/s", "1.0");
    }
}

int main(void) {
    usb_error_t error;
    uint32_t t_plug;
    uint8_t top = 0;  /* its address marks the top of the painted stack */
    size_t length;
    static uint8_t config[64];

    NOTE("start");
    unsigned enum_only = usbtest_param("enum_only", 0);
    if (usbtest_param("cpu6", 0)) {
        boot_Set6MHzMode();
        cycles_per_ms = 6000UL;
    }
    usbtest_stopwatch_start();

    /* P-init */
    {
        TIME_BEGIN(t);
        error = usb_Init(handler, NULL, NULL, USB_DEFAULT_INIT_FLAGS);
        TIME_END(t, "init/usb_init");
    }
    CHECK("perf.init", error == USB_SUCCESS, "-> %d", error);
    {
        TIME_BEGIN(t);
        usb_Cleanup();
        TIME_END(t, "init/usb_cleanup");
    }
    stack_paint();
    usb_Init(handler, NULL, NULL, USB_DEFAULT_INIT_FLAGS);
    METRIC("mem/stack_usb_init", stack_used(&top), "bytes");
    heap_start();

    /* P-events: idle costs */
    {
        TIME_BEGIN(t);
        usb_HandleEvents();
        TIME_END(t, "events/handle_events_idle");
    }
    {
        TIME_BEGIN(t);
        usb_PollTransfers();
        TIME_END(t, "events/poll_transfers_idle");
    }

    /* P-enum: plug to CONNECTED and to ENABLED (the plug happens at the
     * runner's next slice, so these carry a slice of jitter). */
    usbtest_profile(true, "enumeration");
    stack_paint();
    t_plug = usbtest_now();
    REQUEST("plug");
    usbtest_wait(&enabled, 3000);
    if (enabled) {
        /* At once after ENABLED: the bus gap from SET_ADDRESS's status stage
         * to this SETUP is then the library's own SET_ADDRESS recovery. */
        static uint8_t first[8];
        size_t got;
        usb_GetDescriptor(device, USB_DEVICE_DESCRIPTOR, 0, first, sizeof(first), &got);
    }
    METRIC("mem/stack_enumeration", stack_used(&top), "bytes");
    usbtest_profile(false, "enumeration");
    CHECK("perf.enabled", enabled, "no ENABLED event");
    if (!enabled) {
        usb_Cleanup();
        DONE();
        return 0;
    }
    METRIC_TOL("enum/plug_to_connected_ms_x100", ms_x100(t_connected - t_plug), "ms/100", "1.0");
    METRIC_TOL("enum/connected_to_enabled_ms_x100", ms_x100(t_enabled - t_connected), "ms/100",
               "0.05");
    heap_device();
    if (enum_only) {
        usb_Cleanup();
        boot_Set48MHzMode();
        DONE();
        return 0;
    }

    error = usb_GetDescriptor(device, USB_CONFIGURATION_DESCRIPTOR, 0, config, sizeof(config),
                              &length);
    if (error == USB_SUCCESS) {
        TIME_BEGIN(t);
        error = usb_SetConfiguration(device, (usb_configuration_descriptor_t *)config, length);
        TIME_END(t, "enum/set_configuration");
    }
    CHECK("perf.configured", error == USB_SUCCESS, "-> %d", error);
    heap_configured();

    control_costs();
    usbtest_profile(true, "bulk");
    stack_paint();
    bulk_costs();
    METRIC("mem/stack_bulk", stack_used(&top), "bytes");
    usbtest_profile(false, "bulk");
    if (free_list32) {
        heap_transfers();
    }

    /* With interrupts off, so an OS interrupt landing in its 2 ms (8191
     * cycles, depending on when the bus lets the last transfers end) is not
     * counted as the library's cost. */
    int_Disable();
    {
        TIME_BEGIN(t);
        usb_Cleanup();
        TIME_END(t, "init/usb_cleanup_with_device");
    }
    int_Enable();
    DONE();
    return 0;
}

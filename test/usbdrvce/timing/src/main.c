/*
 * Self-check of the timing harness (plan Phase 2): the stopwatch, METRIC
 * reporting, the sync handshake used for CPU-busy windows, and parameters.
 * run_usb_tests.py --param slowdown_cycles=48000 --perf must then fail on
 * exactly timing/work.
 */
#include "usbtest.h"

static volatile uint24_t sink;

static void work(void) {
    for (unsigned i = 0; i < 2000; i++) {
        sink += i * 3;
    }
}

int main(void) {
    NOTE("start");
    uint32_t value;

    usbtest_stopwatch_start();
    NOTE("stopwatch read cost %lu cycles", (unsigned long)usbtest_read_cost);
    {
        /* Exact in CEmu. On hardware a single read can take one more round of
         * timer_GetSafe (about 18 cycles), and the same two reads cost a
         * different amount at another place in flash (OS 5.8.1: 345 cycles
         * in the calibration function, 377 inline; empty windows -18 and
         * +11 in two builds), so allow WINDOW_TOL; NOTE the dearest. */
        int32_t lo = INT32_MAX, hi = INT32_MIN;
        for (uint8_t i = 0; i < 16; i++) {
            uint32_t t0 = usbtest_now();
            int32_t w = (int32_t)(usbtest_now() - t0 - usbtest_read_cost);
            lo = w < lo ? w : lo;
            hi = w > hi ? w : hi;
        }
        value = (uint32_t)lo;
        NOTE("empty windows over 16: min %ld max %ld cycles", (long)lo, (long)hi);
#ifdef USBTEST_HW
#define WINDOW_TOL 48
#else
#define WINDOW_TOL 4
#endif
        CHECK("timing.empty_window_is_zero", lo <= WINDOW_TOL && lo >= -WINDOW_TOL,
              "empty window %ld cycles", (long)lo);
    }
    {
        TIME_BEGIN(spin);
        usbtest_spin_cycles(48000);
        uint32_t t = usbtest_now() - spin_start - usbtest_read_cost;
        METRIC("spin_1ms", t, "cycles");
        /* the spin re-reads the timer, so it may overshoot by one loop pass */
        CHECK("timing.spin_1ms", t >= 48000 && t < 48000 + 2000, "%lu cycles", (unsigned long)t);
    }

    unsigned slowdown = usbtest_param("slowdown_cycles", 0);
    CHECK("timing.param_roundtrip", slowdown == 0 || slowdown >= 1000, "slowdown %u", slowdown);
    {
        TIME_BEGIN(w);
        work();
        if (slowdown) {
            usbtest_spin_cycles(slowdown);
        }
        TIME_END(w, "work");
    }

    usb_Init(NULL, NULL, NULL, USB_DEFAULT_INIT_FLAGS);
    {
        /* Rate of the library's counter against the CPU-clock stopwatch. */
        uint32_t c0 = usb_GetCycleCounter();
        uint32_t t0 = usbtest_now();
        usbtest_spin_cycles(480000);
        uint32_t c1 = usb_GetCycleCounter();
        uint32_t t1 = usbtest_now();
        int32_t skew = (int32_t)((c1 - c0) - (t1 - t0));
        /* report-only: a few cycles of frame-phase noise against a zero
         * baseline; the CHECK below is the real test */
        METRIC_TOL("usb_counter_skew_per_10ms", skew < 0 ? -skew : skew, "cycles", "1.0");
        /* both windows hold one read of each counter, so they differ by less
         * than the read costs if the clocks agree */
        CHECK("timing.usb_counter_is_cpu_clock", skew > -1000 && skew < 1000,
              "over %lu stopwatch cycles usb_GetCycleCounter advanced %lu",
              (unsigned long)(t1 - t0), (unsigned long)(c1 - c0));
        /* The first call after usb_Init handles what init left pending; on
         * hardware it took 2426 cycles, against 178 in CEmu. Log the pending
         * status, then time the first call and 16 later ones apart. */
        NOTE("pending before first HandleEvents: sts %08lx otgisr %08lx isr %08lx "
             "gisr %08lx %08lx %08lx %08lx",
             *(volatile uint32_t *)0xE20014, *(volatile uint32_t *)0xE20084,
             *(volatile uint32_t *)0xE200C0, *(volatile uint32_t *)0xE20140,
             *(volatile uint32_t *)0xE20144, *(volatile uint32_t *)0xE20148,
             *(volatile uint32_t *)0xE2014C);
        TIME_BEGIN(he);
        usb_HandleEvents();
        TIME_END(he, "handle_events_first");
        {
            uint32_t min = UINT32_MAX, max = 0;
            for (uint8_t i = 0; i < 16; i++) {
                uint32_t t = usbtest_now();
                usb_HandleEvents();
                t = usbtest_now() - t - usbtest_read_cost;
                min = t < min ? t : min;
                max = t > max ? t : max;
            }
            METRIC("handle_events_idle", min, "cycles");
            NOTE("handle_events_idle over 16 calls: min %lu max %lu", (unsigned long)min,
                 (unsigned long)max);
        }
    }
    {
        uint32_t t0 = usbtest_now();
        usbtest_pump(10);
        value = usbtest_now() - t0 - usbtest_read_cost;
        METRIC_TOL("pump_10ms", value, "cycles", "0.03");
        /* pump stops at the first loop pass after 10 ms of the library's counter;
         * a pass (idle usb_HandleEvents + a 32-bit division) is ~7000 cycles */
        CHECK("timing.pump_10ms_matches", value >= 480000 && value < 480000 + 24000,
              "stopwatch %lu cycles for 10 ms of usb_GetCycleCounter", (unsigned long)value);
    }
    usbtest_sync("begin:pump_50ms");
    usbtest_pump(50);
    usbtest_sync("end:pump_50ms");
    usb_Cleanup();
    DONE();
    return 0;
}

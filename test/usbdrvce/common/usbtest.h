/*
 * Shared helpers for the usbdrvce runtime tests (see ../README.md).
 * Results go to the debug console, which run_usb_tests.py reads:
 *   TEST <id> PASS | TEST <id> FAIL <detail> | NOTE ... | REQ <word> | DONE <n>
 *   METRIC <id> <value> <unit>
 */
#ifndef USBTEST_H
#define USBTEST_H

#include <debug.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/timers.h>
#include <usbdrvce.h>

static unsigned usbtest_failures;

#define PASS(id) dbg_printf("TEST %s PASS\n", id)
#define FAIL(id, ...) do { \
        usbtest_failures++; \
        dbg_printf("TEST %s FAIL ", id); \
        dbg_printf(__VA_ARGS__); \
        dbg_printf("\n"); \
    } while (0)
/* CHECK(id, condition, failure-format, ...) */
#define CHECK(id, cond, ...) do { \
        if (cond) PASS(id); else FAIL(id, __VA_ARGS__); \
    } while (0)
#define NOTE(...) do { dbg_printf("NOTE "); dbg_printf(__VA_ARGS__); dbg_printf("\n"); } while (0)
#define REQUEST(word) dbg_printf("REQ %s\n", word)
#define REQUEST_ARG(word, fmt, arg) dbg_printf("REQ %s " fmt "\n", word, arg)
#define DONE() dbg_printf("DONE %u\n", usbtest_failures)

/* Milliseconds elapsed since `start`, from the usbdrvce cycle counter (48 MHz). */
static inline uint32_t usbtest_ms_since(uint32_t start) {
    return (usb_GetCycleCounter() - start) / 48000u;
}

/*
 * Pump usbdrvce events until *flag becomes true or timeout_ms passes.
 * Returns the last usb_HandleEvents() error if it was not USB_SUCCESS.
 */
static inline usb_error_t usbtest_wait(volatile bool *flag, uint32_t timeout_ms) {
    uint32_t start = usb_GetCycleCounter();
    while (!*flag) {
        usb_error_t error = usb_HandleEvents();
        if (error != USB_SUCCESS) {
            return error;
        }
        if (usbtest_ms_since(start) >= timeout_ms) {
            return USB_ERROR_TIMEOUT;
        }
    }
    return USB_SUCCESS;
}

/* Run usb_HandleEvents for `ms` milliseconds, ignoring the result. */
static inline void usbtest_pump(uint32_t ms) {
    uint32_t start = usb_GetCycleCounter();
    while (usbtest_ms_since(start) < ms) {
        usb_HandleEvents();
    }
}

/*
 * Timing. The stopwatch is Timer 1 counting CPU cycles, independent of the
 * library under test (usbdrvce owns Timer 2), so it also works before usb_Init.
 * usbtest_stopwatch_start() calibrates away the cost of reading it.
 */
static uint32_t usbtest_read_cost;

static inline uint32_t usbtest_now(void) {
    return timer_GetSafe(1, TIMER_UP);
}

static void usbtest_stopwatch_start(void) {
    timer_Disable(1);
    timer_Set(1, 0);
    timer_Enable(1, TIMER_CPU, TIMER_NOINT, TIMER_UP);
    uint32_t t0 = usbtest_now();
    usbtest_read_cost = usbtest_now() - t0;
}

/* Fixed work: the baseline holds the value exactly (runs are deterministic). */
#define METRIC(id, value, unit) \
    dbg_printf("METRIC %s %lu %s\n", id, (unsigned long)(value), unit)
/* Windows that wait for time to pass land at a phase of the counter that
 * shifts with unrelated code: tolerance is a fraction, as text ("0.03"). */
#define METRIC_TOL(id, value, unit, tol) \
    dbg_printf("METRIC %s %lu %s tol=" tol "\n", id, (unsigned long)(value), unit)
/* TIME_BEGIN(t); ...code...; TIME_END(t, "id") prints the CPU cycles taken. */
#define TIME_BEGIN(t) uint32_t t##_start = usbtest_now()
#define TIME_END(t, id) METRIC(id, usbtest_now() - t##_start - usbtest_read_cost, "cycles")

/*
 * Handshakes with the runner. The calculator prints a request with the address
 * of a small block, then spins until the runner has acted and set `done`
 * (the runner acts between run slices, so the spin is never inside a window).
 */
struct usbtest_handshake {
    volatile uint8_t done;
    volatile uint24_t value;
};

/* REQ sync <addr> <label>: the runner snapshots its cycle counters under label.
 * usbtest_sync("begin:x") ... usbtest_sync("end:x") makes the runner report
 * x.cpu_busy (permille of the window's cycles not spent halted) and
 * x.window_cycles. Needs usbtest_stopwatch_start(). */
static uint32_t usbtest_sync_start;

static void usbtest_sync(const char *label) {
    static struct usbtest_handshake hs;
    /* The runner reads its counters only between run slices, after this
     * request is printed, so the window's length comes from the stopwatch:
     * from the end of the begin handshake to the start of the end one. */
    uint32_t window = usbtest_now() - usbtest_sync_start;
    hs.done = 0;
    dbg_printf("REQ sync %06X %s %lu\n", (unsigned)&hs, label, (unsigned long)window);
    while (!hs.done) {
    }
    usbtest_sync_start = usbtest_now();
}

/* REQ profile on|off <addr> <label> <usb_Init stub>: the runner profiles the
 * library's code (CEmu pc-profile) between "on" and "off" and writes a report
 * of cycles per library function, labelled <label>. The stub's address lets
 * the runner find where LibLoad put the library. */
static void usbtest_profile(bool on, const char *label) {
    static struct usbtest_handshake hs;
    hs.done = 0;
    dbg_printf("REQ profile %s %06X %s %06X\n", on ? "on" : "off", (unsigned)&hs, label,
               (unsigned)usb_Init);
    while (!hs.done) {
    }
}

/* REQ param <name> <addr> <default>: returns the scenario's or the command
 * line's value for name (run_usb_tests.py --param name=value). */
static unsigned usbtest_param(const char *name, unsigned fallback) {
    static struct usbtest_handshake hs;
    hs.done = 0;
    hs.value = fallback;
    dbg_printf("REQ param %s %06X %u\n", name, (unsigned)&hs, fallback);
    while (!hs.done) {
    }
    return hs.value;
}

/* Busy-wait n CPU cycles on the stopwatch (for the timing self-check). */
static inline void usbtest_spin_cycles(uint32_t n) {
    uint32_t start = usbtest_now();
    while (usbtest_now() - start < n) {
    }
}

#endif

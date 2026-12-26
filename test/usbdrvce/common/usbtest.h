/*
 * Shared helpers for the usbdrvce runtime tests (see ../README.md).
 * Results go to the debug console, which run_usb_tests.py reads:
 *   TEST <id> PASS | TEST <id> FAIL <detail> | NOTE ... | REQ <word> | DONE <n>
 *   METRIC <id> <value> <unit>
 *
 * Hardware mode (-DUSBTEST_HW, Phase 7; see ../hw/README.md): the same lines
 * are kept in RAM and written to the AppVar UTLOG and to the screen only at
 * blocking points (a REQ, DONE, a full buffer), so that slow output does not
 * change what the tests measure. A REQ shows a prompt and waits for [enter].
 * Parameters come from the AppVar UTPARAM ("name=value" lines). A debug
 * build also mirrors every line to the debug console, so run_usb_tests.py
 * --hw-mode can drive a hardware build in CEmu and compare UTLOG with it.
 */
#ifndef USBTEST_H
#define USBTEST_H

#include <debug.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/timers.h>
#include <usbdrvce.h>

static unsigned usbtest_failures;

/* Programs record each event their handler gets with USBTEST_EVENT(event).
 * A hardware build shows the last one and a count while it waits for a key
 * (see usbtest_wait_key_pump), so a frozen screen shows how far the library
 * got. */
static volatile uint8_t usbtest_last_event = 0xFF;
static volatile uint8_t usbtest_events;
#define USBTEST_EVENT(event) (usbtest_last_event = (uint8_t)(event), usbtest_events++)

#ifdef USBTEST_HW
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fileioc.h>
#include <ti/getcsc.h>
#include <ti/info.h>
#include <ti/screen.h>

/* The log AppVar. A release hardware build names it after the program
 * (-DUSBTEST_LOG=LINIT for UINIT, see hw/run_hw_tests.py prepare), so a
 * batch of programs can run back to back and every log be fetched after. */
#ifdef USBTEST_LOG
#define USBTEST_STR2(x) #x
#define USBTEST_STR(x) USBTEST_STR2(x)
#define USBTEST_LOG_NAME USBTEST_STR(USBTEST_LOG)
#else
#define USBTEST_LOG_NAME "UTLOG"
#endif
#define USBTEST_PARAM_NAME "UTPARAM"

static char usbtest_line[256];
static size_t usbtest_line_len;
static char usbtest_log[4096];
static size_t usbtest_log_len;
static bool usbtest_log_started;

/* The home screen holds 10 rows of 26 characters, and os_NewLine
 * garbles it when full if the OS's auto-scroll flag is off, as it is in a
 * program started from Cesium. So the harness keeps the last rows itself and
 * redraws them: rows 0-8 show the end of the log, wrapped at 26
 * characters, and row 9 the prompt, if any. */
#define USBTEST_COLS 26
#define USBTEST_LOG_ROWS 9
static char usbtest_screen[USBTEST_LOG_ROWS][USBTEST_COLS + 1];
static uint8_t usbtest_screen_rows;

static void usbtest_screen_line(const char *text) {
    do {
        size_t n = strlen(text);
        if (n > USBTEST_COLS) {
            n = USBTEST_COLS;
        }
        if (usbtest_screen_rows == USBTEST_LOG_ROWS) {
            memmove(usbtest_screen[0], usbtest_screen[1], sizeof(usbtest_screen[0]) * (USBTEST_LOG_ROWS - 1));
            usbtest_screen_rows--;
        }
        memcpy(usbtest_screen[usbtest_screen_rows], text, n);
        usbtest_screen[usbtest_screen_rows++][n] = '\0';
        text += n;
    } while (*text);
}

static void usbtest_screen_draw(const char *prompt) {
    os_ClrHomeFull();
    for (uint8_t row = 0; row < usbtest_screen_rows; row++) {
        os_SetCursorPos(row, 0);
        os_PutStrFull(usbtest_screen[row]);
    }
    if (prompt) {
        os_SetCursorPos(USBTEST_LOG_ROWS, 0);
        os_PutStrFull(prompt);
    }
}

/* Writes the buffered lines to UTLOG and to the screen. */
static void usbtest_flush(void) {
    uint8_t handle;
    size_t i, start;
    if (!usbtest_log_len) {
        return;
    }
    handle = ti_Open(USBTEST_LOG_NAME, usbtest_log_started ? "a" : "w");
    if (handle) {
        ti_Write(usbtest_log, 1, usbtest_log_len, handle);
        ti_Close(handle);
    }
    usbtest_log_started = true;
    for (start = i = 0; i < usbtest_log_len; i++) {
        if (usbtest_log[i] == '\n') {
            usbtest_log[i] = '\0';
            usbtest_screen_line(usbtest_log + start);
            start = i + 1;
        }
    }
    usbtest_log_len = 0;
    usbtest_screen_draw(NULL);
}

static void usbtest_printf(const char *format, ...);

/* The first log line says what the run is on (no calculator ID). */
static void usbtest_log_system(void) {
    const system_info_t *info = os_GetSystemInfo();
    /* No flash wait states: 0xE00005 (port 0x1005) reads 0 from a program on
     * hardware (OS 5.8.1), though CEmu returns the real value. */
    usbtest_printf("NOTE hw os=%u.%u.%u.%04u boot=%u.%u.%u.%04u hwver=%u type=%u\n",
                   info->osMajorVersion, info->osMinorVersion, info->osRevisionVersion,
                   info->osBuildVersion, info->bootMajorVersion, info->bootMinorVersion,
                   info->bootRevisionVersion, info->bootBuildVersion, info->hardwareVersion,
                   info->hardwareType);
}

/* printf into the current line; a complete line goes to the log buffer. */
static void usbtest_printf(const char *format, ...) {
    static bool system_logged;
    va_list args;
    int n;
    if (!system_logged) {
        system_logged = true;
        usbtest_log_system();
    }
    va_start(args, format);
    n = vsnprintf(usbtest_line + usbtest_line_len, sizeof(usbtest_line) - usbtest_line_len,
                  format, args);
    va_end(args);
    if (n > 0) {
        usbtest_line_len += (size_t)n;
        if (usbtest_line_len > sizeof(usbtest_line) - 2) {
            usbtest_line_len = sizeof(usbtest_line) - 2;
            usbtest_line[usbtest_line_len++] = '\n';
            usbtest_line[usbtest_line_len] = '\0';
        }
    }
    if (!usbtest_line_len || usbtest_line[usbtest_line_len - 1] != '\n') {
        return;
    }
    dbg_printf("%s", usbtest_line);  /* nothing in a release build */
    if (usbtest_log_len + usbtest_line_len > sizeof(usbtest_log)) {
        usbtest_flush();
    }
    memcpy(usbtest_log + usbtest_log_len, usbtest_line, usbtest_line_len);
    usbtest_log_len += usbtest_line_len;
    usbtest_line_len = 0;
}

/* Waits for [enter] (or [clear]) after showing what to do. With pump, it
 * keeps calling usb_HandleEvents meanwhile, as the program does in CEmu while
 * the runner carries out a request: a person's unplug and plug are then
 * seen one at a time (see B19 for what happens when they are not). */
static void usbtest_wait_key_pump(const char *prompt, bool pump) {
    uint8_t key;
    usbtest_flush();
    usbtest_screen_draw(prompt);
    while (os_GetCSC()) {
    }
    /* Debug builds: run_usb_tests.py --hw-mode presses [enter], again every
     * 300 ms until KEYOK, as a person would when a press goes unseen (a
     * press is missed while usb_HandleEvents is in an enumeration delay). */
    dbg_printf("WAITKEY\n");
    uint16_t loops = 0;
    do {
        if (pump) {
            usb_HandleEvents();
            /* Status after the prompt ("ENTER when done", 15 columns): loop
             * count / 256 (moves while usb_HandleEvents keeps returning), the
             * last event in hex and the number of events.  If it stops, the
             * library hung; if it moves and [enter] does nothing, the key is
             * not seen. */
            if (!(++loops & 0xFF)) {
                char status[11];
                snprintf(status, sizeof(status), "%3u %02X %3u", (unsigned)(loops >> 8) % 1000u,
                         (unsigned)usbtest_last_event, (unsigned)usbtest_events);
                os_SetCursorPos(USBTEST_LOG_ROWS, 16);
                os_PutStrFull(status);
            }
        }
        key = os_GetCSC();
    } while (key != sk_Enter && key != sk_Clear);
    dbg_printf("KEYOK\n");  /* debug builds: the runner stops pressing */
}

static void usbtest_wait_key(const char *prompt) {
    usbtest_wait_key_pump(prompt, false);
}

/* Only plug, unplug and replug need a person (or a switchable hub) and wait
 * for [enter]. Other requests (hub, fault, sync-halted) are for a peer that
 * acts by itself, mid-run, while the library keeps handling events, so
 * waiting there would change what the test does: they are only logged. */
static void usbtest_request_pump(const char *line, bool pump) {
    bool manual = !strncmp(line, "plug", 4) || !strncmp(line, "unplug", 6) ||
                  !strncmp(line, "replug", 6);
    usbtest_printf("REQ %s\n", line);
    if (manual) {
        usbtest_wait_key_pump("ENTER when done", pump); /* no [ ]: 0x5B is theta in the OS font */
    }
}

static void usbtest_request(const char *line) {
    usbtest_request_pump(line, true);
}

static void usbtest_done(void) {
    usbtest_printf("DONE %u\n", usbtest_failures);
    usbtest_wait_key(usbtest_failures ? "FAILURES - log in " USBTEST_LOG_NAME
                                      : "all passed - log in " USBTEST_LOG_NAME);
}

#define USBTEST_PRINTF usbtest_printf
#define REQUEST(word) usbtest_request(word)
#define REQUEST_ARG(word, fmt, arg) do { \
        char usbtest_req[64]; \
        snprintf(usbtest_req, sizeof(usbtest_req), "%s " fmt, word, arg); \
        usbtest_request(usbtest_req); \
    } while (0)
/* A request carried out while the program is busy: no usb_HandleEvents
 * until the program goes on. */
#define REQUEST_BUSY(word) usbtest_request_pump(word, false)
#define DONE() usbtest_done()
#else
#define USBTEST_PRINTF dbg_printf
#define REQUEST(word) dbg_printf("REQ %s\n", word)
#define REQUEST_ARG(word, fmt, arg) dbg_printf("REQ %s " fmt "\n", word, arg)
#define REQUEST_BUSY(word) REQUEST(word)
#define DONE() dbg_printf("DONE %u\n", usbtest_failures)
#endif

#define PASS(id) USBTEST_PRINTF("TEST %s PASS\n", id)
#define FAIL(id, ...) do { \
        usbtest_failures++; \
        USBTEST_PRINTF("TEST %s FAIL ", id); \
        USBTEST_PRINTF(__VA_ARGS__); \
        USBTEST_PRINTF("\n"); \
    } while (0)
/* CHECK(id, condition, failure-format, ...) */
#define CHECK(id, cond, ...) do { \
        if (cond) PASS(id); else FAIL(id, __VA_ARGS__); \
    } while (0)
#define NOTE(...) do { \
        USBTEST_PRINTF("NOTE "); USBTEST_PRINTF(__VA_ARGS__); USBTEST_PRINTF("\n"); \
    } while (0)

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

/* One sample of the read cost, in straight-line code like the windows it
 * is subtracted from (a loop body compiles differently: 27 cycles less). */
static __attribute__((noinline)) uint32_t usbtest_read_cost_sample(void) {
    uint32_t t0 = usbtest_now();
    return usbtest_now() - t0;
}

static void usbtest_stopwatch_start(void) {
    timer_Disable(1);
    timer_Set(1, 0);
    timer_Enable(1, TIMER_CPU, TIMER_NOINT, TIMER_UP);
    /* timer_GetSafe reads until two reads agree: on hardware a read now and
     * then takes one more round (about 18 cycles), so take the cheapest of
     * several samples (CEmu: all equal). */
    usbtest_read_cost = UINT32_MAX;
    for (uint8_t i = 0; i < 16; i++) {
        uint32_t cost = usbtest_read_cost_sample();
        if (cost < usbtest_read_cost) {
            usbtest_read_cost = cost;
        }
    }
}

/* Fixed work: the baseline holds the value exactly (runs are deterministic). */
#define METRIC(id, value, unit) \
    USBTEST_PRINTF("METRIC %s %lu %s\n", id, (unsigned long)(value), unit)
/* Windows that wait for time to pass land at a phase of the counter that
 * shifts with unrelated code: tolerance is a fraction, as text ("0.03"). */
#define METRIC_TOL(id, value, unit, tol) \
    USBTEST_PRINTF("METRIC %s %lu %s tol=" tol "\n", id, (unsigned long)(value), unit)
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

#ifdef USBTEST_HW
/* No runner to count halted cycles: only the window's length is recorded. */
static void usbtest_sync(const char *label) {
    USBTEST_PRINTF("NOTE sync %s %lu\n", label, (unsigned long)(usbtest_now() - usbtest_sync_start));
    usbtest_sync_start = usbtest_now();
}

/* CEmu's pc-profile only. */
static void usbtest_profile(bool on, const char *label) {
    (void)on; (void)label;
}

/* The value of name in the AppVar UTPARAM ("name=value" lines), else fallback.
 * The value used is logged, so a run records its parameters. */
static unsigned usbtest_param(const char *name, unsigned fallback) {
    static char text[256];
    static bool loaded;
    unsigned value = fallback;
    size_t length = strlen(name);
    const char *p;
    if (!loaded) {
        uint8_t handle = ti_Open(USBTEST_PARAM_NAME, "r");
        if (handle) {
            ti_Read(text, 1, sizeof(text) - 1, handle);
            ti_Close(handle);
        }
        loaded = true;
    }
    for (p = text; *p; p = strchr(p, '\n') ? strchr(p, '\n') + 1 : p + strlen(p)) {
        if (!strncmp(p, name, length) && p[length] == '=') {
            value = (unsigned)strtoul(p + length + 1, NULL, 0);
            break;
        }
    }
    USBTEST_PRINTF("NOTE param %s=%u\n", name, value);
    return value;
}
#else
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
#endif

/* Busy-wait n CPU cycles on the stopwatch (for the timing self-check). */
static inline void usbtest_spin_cycles(uint32_t n) {
    uint32_t start = usbtest_now();
    while (usbtest_now() - start < n) {
    }
}

#endif

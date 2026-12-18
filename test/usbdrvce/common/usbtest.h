/*
 * Shared helpers for the usbdrvce runtime tests (see ../README.md).
 * Results go to the debug console, which run_usb_tests.py reads:
 *   TEST <id> PASS | TEST <id> FAIL <detail> | NOTE ... | REQ <word> | DONE <n>
 */
#ifndef USBTEST_H
#define USBTEST_H

#include <debug.h>
#include <stdbool.h>
#include <stdint.h>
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

#endif

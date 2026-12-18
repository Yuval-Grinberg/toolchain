/*
 * T-timer: the timer scheduling API. Audit items B2, D1-D3.
 * Header: usb_StartTimerCycles "Starts a timer that expires after
 * timeout_cycles"; usb_RepeatTimerCycles starts one that expires
 * interval_cycles "after it last expired" (a handler calls it again to keep
 * repeating, as the timer example does); usb_StopTimer stops one. All three
 * "May be called from within timer->handler itself".
 * Times are measured with the test stopwatch (Timer 1), not the library's
 * own Timer 2 counter.
 */
#include "usbtest.h"

#define MS (48000u)
#define TOLERANCE_CYCLES (1 * MS) /* +-1 ms */

static unsigned once_fired, repeat_fired, restart_fired, order_pos;
static uint32_t fired_at[8];
static uint8_t order[3];
static usb_error_t handler_result;

typedef struct {
    usb_timer_t timer;
    uint8_t id;
} id_timer_t;

static usb_error_t once(usb_timer_t *timer) {
    (void)timer;
    fired_at[once_fired < 8 ? once_fired : 7] = usbtest_now();
    once_fired++;
    return handler_result;
}

static usb_error_t repeat(usb_timer_t *timer) {
    fired_at[repeat_fired < 8 ? repeat_fired : 7] = usbtest_now();
    if (++repeat_fired < 5) {
        usb_RepeatTimerMs(timer, 4); /* allowed from within the handler */
    }
    return USB_SUCCESS;
}

static usb_error_t restart(usb_timer_t *timer) {
    if (++restart_fired == 1) {
        usb_StartTimerMs(timer, 3);
    }
    return USB_SUCCESS;
}

static usb_error_t stop_self(usb_timer_t *timer) {
    once_fired++;
    usb_StopTimer(timer); /* not in the list any more: must be harmless */
    return USB_SUCCESS;
}

static usb_error_t record(usb_timer_t *timer) {
    if (order_pos < sizeof(order)) {
        order[order_pos++] = ((id_timer_t *)timer)->id;
    }
    return USB_SUCCESS;
}

static uint32_t diff(uint32_t a, uint32_t b) {
    return a > b ? a - b : b - a;
}

#define INT_MASK (*(volatile uint32_t *)0xF00004)
#define TMR_INT_MASK (*(volatile uint32_t *)0xF20038)

int main(void) {
    NOTE("start");
    static usb_timer_t t_once, t_repeat, t_stopped, t_restart, t_self;
    static id_timer_t t_order[3];
    uint32_t start;
    usb_error_t error;

    usbtest_stopwatch_start();
    usb_Init(NULL, NULL, NULL, USB_DEFAULT_INIT_FLAGS);

    /* One shot, polled with usb_HandleEvents. */
    t_once.handler = once;
    handler_result = USB_SUCCESS;
    start = usbtest_now();
    usb_StartTimerMs(&t_once, 10);
    usbtest_pump(5);
    CHECK("timer.not_early", once_fired == 0, "fired after 5 of 10 ms");
    usbtest_pump(20);
    CHECK("timer.one_shot_fires", once_fired == 1, "fired %u times", once_fired);
    CHECK("timer.one_shot_on_time", once_fired && diff(fired_at[0] - start, 10 * MS) <= TOLERANCE_CYCLES,
          "fired after %lu cycles, expected %lu", (unsigned long)(fired_at[0] - start),
          (unsigned long)(10 * MS));
    usbtest_pump(30);
    CHECK("timer.one_shot_once", once_fired == 1, "fired %u times", once_fired);

    /* usb_WaitForEvents wakes up for a timer with nothing attached. */
    once_fired = 0;
    start = usbtest_now();
    usb_StartTimerMs(&t_once, 7);
    error = usb_WaitForEvents();
    {
        uint32_t took = usbtest_now() - start;
        CHECK("timer.wait_for_events_wakes", error == USB_SUCCESS && once_fired == 1 &&
              diff(took, 7 * MS) <= TOLERANCE_CYCLES,
              "-> %d, fired %u, returned after %lu cycles (expected %lu)", error, once_fired,
              (unsigned long)took, (unsigned long)(7 * MS));
        METRIC_TOL("timer/wait_7ms_cycles", took, "cycles", "0.03");
    }

    /* Repeating from the handler, every 4 ms, without drift. */
    t_repeat.handler = repeat;
    start = usbtest_now();
    usb_StartTimerMs(&t_repeat, 4);
    while (repeat_fired < 5 && usbtest_now() - start < 60 * MS) {
        usb_WaitForEvents();
    }
    CHECK("timer.repeat_in_handler", repeat_fired == 5, "repeat fired %u times", repeat_fired);
    CHECK("timer.repeat_no_drift", repeat_fired == 5 && diff(fired_at[4] - start, 20 * MS) <= TOLERANCE_CYCLES,
          "5th expiry after %lu cycles, expected %lu", (unsigned long)(fired_at[4] - start),
          (unsigned long)(20 * MS));

    /* Restart from within its own handler. */
    t_restart.handler = restart;
    usb_StartTimerMs(&t_restart, 3);
    usbtest_pump(20);
    CHECK("timer.restart_in_handler", restart_fired == 2, "fired %u times", restart_fired);

    /* Stop from within its own handler. */
    once_fired = 0;
    t_self.handler = stop_self;
    usb_StartTimerMs(&t_self, 2);
    usbtest_pump(10);
    CHECK("timer.stop_self_in_handler", once_fired == 1, "fired %u times", once_fired);

    /* Stop before expiry. */
    t_stopped.handler = once;
    once_fired = 0;
    usb_StartTimerMs(&t_stopped, 10);
    usb_StopTimer(&t_stopped);
    usbtest_pump(30);
    CHECK("timer.stop_cancels", once_fired == 0, "stopped timer fired %u times", once_fired);

    /* Expiry order follows the expiry times, not the start order. */
    for (uint8_t i = 0; i < 3; i++) {
        t_order[i].timer.handler = record;
        t_order[i].id = i;
    }
    usb_StartTimerMs(&t_order[0].timer, 9);
    usb_StartTimerMs(&t_order[1].timer, 3);
    usb_StartTimerMs(&t_order[2].timer, 6);
    usbtest_pump(20);
    CHECK("timer.expiry_order", order_pos == 3 && order[0] == 1 && order[1] == 2 && order[2] == 0,
          "order %u %u %u (%u fired)", order[0], order[1], order[2], order_pos);

    /* A handler's error is returned by usb_HandleEvents. */
    once_fired = 0;
    handler_result = USB_ERROR_FAILED;
    usb_StartTimerMs(&t_once, 2);
    start = usb_GetCycleCounter();
    error = USB_SUCCESS;
    while (error == USB_SUCCESS && usbtest_ms_since(start) < 20) {
        error = usb_HandleEvents();
    }
    CHECK("timer.handler_error_returned", error == USB_ERROR_FAILED && once_fired == 1,
          "usb_HandleEvents -> %d, fired %u", error, once_fired);
    handler_result = USB_SUCCESS;

    /* usb_Cleanup with a timer pending leaves no timer interrupt behind. */
    usb_StartTimerMs(&t_once, 50);
    usb_WaitForEvents(); /* arms nothing that outlives cleanup... */
    usb_Cleanup();
    CHECK("timer.cleanup_disarms", !(INT_MASK & (1u << 2)) && !(TMR_INT_MASK & (1u << 3)),
          "intMask %06lX tmrIntMask %03lX", (unsigned long)INT_MASK, (unsigned long)TMR_INT_MASK);
    DONE();
    return 0;
}

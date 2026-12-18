/*
 * T-timer: the timer scheduling API. Audit items B2, D1-D3.
 * Header: usb_StartTimerCycles "Starts a timer that expires after
 * timeout_cycles", usb_RepeatTimerCycles repeats, usb_StopTimer stops.
 */
#include "usbtest.h"

static unsigned once_fired, repeat_fired;

static usb_error_t once(usb_timer_t *timer) {
    (void)timer;
    once_fired++;
    return USB_SUCCESS;
}

static usb_error_t repeat(usb_timer_t *timer) {
    repeat_fired++;
    if (repeat_fired == 5) {
        usb_StopTimer(timer); /* allowed from within the handler */
    }
    return USB_SUCCESS;
}

int main(void) {
    NOTE("start");
    static usb_timer_t t_once, t_repeat, t_stopped;

    usb_Init(NULL, NULL, NULL, USB_DEFAULT_INIT_FLAGS);

    t_once.handler = once;
    usb_StartTimerMs(&t_once, 10);
    usbtest_pump(5);
    CHECK("timer.not_early", once_fired == 0, "fired after 5 of 10 ms");
    usbtest_pump(20);
    CHECK("timer.one_shot_fires", once_fired == 1, "fired %u times", once_fired);
    usbtest_pump(30);
    CHECK("timer.one_shot_once", once_fired == 1, "fired %u times", once_fired);

    t_repeat.handler = repeat;
    usb_RepeatTimerMs(&t_repeat, 4);
    usbtest_pump(60);
    CHECK("timer.repeat_and_stop_in_handler", repeat_fired == 5, "repeat fired %u times",
          repeat_fired);

    t_stopped.handler = once;
    once_fired = 0;
    usb_StartTimerMs(&t_stopped, 10);
    usb_StopTimer(&t_stopped);
    usbtest_pump(30);
    CHECK("timer.stop_cancels", once_fired == 0, "stopped timer fired %u times", once_fired);

    usb_Cleanup();
    DONE();
    return 0;
}

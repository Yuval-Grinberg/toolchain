/*
 * The shipped device_echo example, under a scripted host (scenarios.py,
 * _example_device_script).  The host checks the echoes; this side only plugs
 * the cable and presses [clear] once the host had time for its script.
 */
#include "usbtest.h"

#include <ti/getcsc.h>

#define RUN_MS 6000

int example_main(void);

static uint32_t start_time;
static bool plugged;

/* Called by the example in place of os_GetCSC, once per loop. */
uint8_t example_key(void) {
    if (!plugged) {
        plugged = true;
        start_time = usbtest_now();
        REQUEST("plug");
    }
    return (usbtest_now() - start_time) / 48000 >= RUN_MS ? sk_Clear : 0;
}

int main(void) {
    NOTE("start");
    usbtest_stopwatch_start();
    example_main();
    /* An error ends the example's loop early. */
    uint32_t ms = (usbtest_now() - start_time) / 48000;
    CHECK("example.device_echo_no_error", plugged && ms >= RUN_MS,
          "ended by itself after %lu ms", (unsigned long)ms);
    DONE();
    return 0;
}

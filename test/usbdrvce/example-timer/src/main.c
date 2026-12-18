/*
 * D3: the shipped timer example must finish by itself. Its four timers count
 * 10/20/40/80 times every 1000/500/250/125 ms, so it should return after
 * about 10 s. (Its return value is not checked: the example relies on main's
 * implicit return 0, which the renamed function does not get.)
 */
#include "usbtest.h"

int example_main(void);

int main(void) {
    NOTE("start");
    usbtest_stopwatch_start();
    uint32_t start = usbtest_now();
    example_main();
    uint32_t ms = (usbtest_now() - start) / 48000;
    NOTE("example returned after %lu ms", (unsigned long)ms);
    CHECK("example.timer_terminates", ms >= 9900 && ms <= 10500,
          "returned after %lu ms, expected about 10000", (unsigned long)ms);
    DONE();
    return 0;
}

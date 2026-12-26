/*
 * The shipped host_echo example against three devices in turn: the loopback
 * device with the example's IDs, one with other IDs (which must get no bulk
 * data, see scenarios.py), and the first one again.  The test reads what the
 * example prints, and presses [clear] at the end.
 */
#include "usbtest.h"

#include <string.h>
#include <ti/getcsc.h>

#define STEP_MS 5000
#define UNPLUGGED_MS 200

int example_main(void);

static const struct {
    const char *request, *id, *expected;
} steps[] = {
    { "plug echo", "example.host_echo", "Echo OK" },
    { "plug other", "example.host_other_device_refused", "Not an echo device" },
    { "plug echo", "example.host_echo_after_replug", "Echo OK" },
};
#define STEPS (sizeof(steps) / sizeof(*steps))

static uint8_t step;
static bool plugged, printed;
static uint32_t since;
static char last[32];

static uint32_t elapsed(void) {
    return (usbtest_now() - since) / 48000;
}

/* Called by the example in place of os_PutStrFull. */
void example_print(const char *text) {
    NOTE("example: %s", text);
    if (plugged) {
        strncpy(last, text, sizeof(last) - 1);
        printed = true;
    }
}

/* Called by the example in place of os_GetCSC, once per loop. */
uint8_t example_key(void) {
    if (step == STEPS) {
        return sk_Clear;
    }
    if (!plugged) {
        if (!step || elapsed() >= UNPLUGGED_MS) {
            plugged = true;
            printed = false;
            since = usbtest_now();
            REQUEST(steps[step].request);
        }
    } else if (printed || elapsed() >= STEP_MS) {
        CHECK(steps[step].id, printed && !strcmp(last, steps[step].expected),
              "printed \"%s\"", printed ? last : "nothing");
        REQUEST("unplug");
        plugged = false;
        since = usbtest_now();
        step++;
    }
    return 0;
}

int main(void) {
    NOTE("start");
    usbtest_stopwatch_start();
    example_main();
    CHECK("example.host_no_error", step == STEPS, "ended by itself in step %u", step);
    DONE();
    return 0;
}

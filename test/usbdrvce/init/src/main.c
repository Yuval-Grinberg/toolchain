/* T-init: library lifecycle with nothing plugged in. Audit items D17, D28. */
#include "usbtest.h"
#include <stdio.h>

static unsigned events_seen;
static unsigned role_events;
static usb_role_t last_role;
static bool in_init;
static unsigned role_events_in_init;
/* Events from usb_Init to the end of the first pump. On hardware (OS
 * 5.8.1, cable plugged in) usb_Init leaves the device Idle and Wakeup
 * interrupts pending and the first usb_HandleEvents clears them (2850
 * cycles with a NULL callback); CEmu raises neither. */
static bool first_pump;

/* PHY TMSR (bit 0 Unplug), OTG CSR bits 16-19 (B session end, B session
 * valid, A session valid, A VBUS valid: is a cable powered), device group 2
 * ISR (0x200 Idle, 0x400 Wakeup) and its mask. */
static void usb_state(const char *when) {
    NOTE("%s: TMSR %02x OTGCSR %06lx dev ISR2 %04x IMR2 %04x", when,
         *(volatile uint8_t *)0xE20114, *(volatile uint32_t *)0xE20080 & 0xFFFFFF,
         *(volatile uint16_t *)0xE2014C, *(volatile uint16_t *)0xE2013C);
}
static uint8_t first_pump_events[8], first_pump_len;

static usb_error_t handler(usb_event_t event, void *event_data, usb_callback_data_t *data) {
    (void)data;
    events_seen++;
    if (first_pump && first_pump_len < sizeof(first_pump_events)) {
        first_pump_events[first_pump_len++] = (uint8_t)event;
    }
    if (event == USB_ROLE_CHANGED_EVENT) {
        role_events++;
        last_role = *(usb_role_t *)event_data;
        if (in_init) {
            role_events_in_init++;
        }
    }
    return USB_SUCCESS;
}

int main(void) {
    NOTE("start");
    usb_error_t error;

    /* D28: usb_Init dispatches USB_ROLE_CHANGED_EVENT from inside the call. */
    in_init = true;
    error = usb_Init(handler, NULL, NULL, USB_DEFAULT_INIT_FLAGS);
    in_init = false;
    usb_state("right after usb_Init");
    first_pump = true;  /* record events until the first pump below ends */
    CHECK("init.returns_success", error == USB_SUCCESS, "usb_Init -> %d", error);
    CHECK("init.role_changed_during_init", role_events_in_init == 1,
          "role events during usb_Init: %u", role_events_in_init);
    NOTE("role after init: event=%02X GetRole=%02X", last_role, usb_GetRole());

    /* Timer 2 counter helpers work (D1: not all timer functions are broken). */
    CHECK("init.ms_to_cycles", usb_MsToCycles(1) == 48000u && usb_MsToCycles(10) == 480000u,
          "usb_MsToCycles(1)=%lu", (unsigned long)usb_MsToCycles(1));
    {
        uint32_t a = usb_GetCycleCounter();
        usbtest_pump(5);
        uint32_t b = usb_GetCycleCounter();
        first_pump = false;
        {
            char list[8 * 3 + 1] = "none";
            for (uint8_t i = 0; i < first_pump_len; i++) {
                sprintf(list + i * 3, "%02X ", first_pump_events[i]);
            }
            NOTE("events of the first usb_HandleEvents calls (5 ms pump): %s", list);
            usb_state("after them");
        }
        {
            /* usb_Init masks device Idle: on hardware it is pending with a
             * cable plugged in, and must not be dispatched along with the
             * Wakeup that is. */
            bool idle = false;
            for (uint8_t i = 0; i < first_pump_len; i++) {
                idle |= first_pump_events[i] == USB_DEVICE_IDLE_INTERRUPT;
            }
            CHECK("init.masked_idle_not_dispatched", !idle, "IDLE dispatched by the first pump");
        }
        uint32_t ms = (b - a) / 48000u;
        CHECK("init.cycle_counter_advances", ms >= 5 && ms <= 7, "5 ms pump took %lu ms",
              (unsigned long)ms);
    }
    {
        uint24_t a = usb_GetCounter();
        usbtest_pump(4);
        uint24_t b = usb_GetCounter();
        /* "375 per 2 ms" (48000 / 256 per ms) */
        unsigned diff = (unsigned)(b - a);
        CHECK("init.counter_rate", diff >= 700 && diff <= 1000, "4 ms advanced counter by %u", diff);
    }

    CHECK("init.handle_events_idle", usb_HandleEvents() == USB_SUCCESS, "HandleEvents failed");

    /* After cleanup every API reports USB_ERROR_SYSTEM (usbInited != 1). */
    usb_Cleanup();
    error = usb_ResetDevice(usb_RootHub());
    CHECK("init.system_after_cleanup", error == USB_ERROR_SYSTEM, "ResetDevice after Cleanup -> %d", error);
    /* D29: the event pump does not check usbInited and runs on zeroed state. */
    error = usb_HandleEvents();
    CHECK("init.handle_events_after_cleanup_is_system", error == USB_ERROR_SYSTEM,
          "HandleEvents after Cleanup -> %d", error);

    /* Re-init works and fires the role event again. */
    role_events = 0;
    error = usb_Init(handler, NULL, NULL, USB_DEFAULT_INIT_FLAGS);
    CHECK("init.reinit", error == USB_SUCCESS && role_events == 1, "reinit -> %d, role events %u",
          error, role_events);
    usb_Cleanup();

    /* A NULL callback is accepted (undocumented). */
    error = usb_Init(NULL, NULL, NULL, USB_DEFAULT_INIT_FLAGS);
    usb_state("usb_Init(NULL), before HandleEvents");
    {
        uint32_t t = usb_GetCycleCounter();
        usb_error_t pump = usb_HandleEvents();
        t = usb_GetCycleCounter() - t;
        CHECK("init.null_callback", error == USB_SUCCESS && pump == USB_SUCCESS,
              "usb_Init(NULL) -> %d", error);
        NOTE("its first HandleEvents took %lu cycles", (unsigned long)t);
    }
    usb_state("after it");
    usb_Cleanup();

    /* D17: enabling the timer 3 interrupt makes calls fail with USB_ERROR_SYSTEM. */
    error = usb_Init(handler, NULL, NULL, USB_DEFAULT_INIT_FLAGS);
    {
        volatile uint24_t *int_mask = (volatile uint24_t *)0xF00004;
        uint24_t saved = *int_mask;
        *int_mask = saved | (1 << 3); /* intTmr3 */
        error = usb_ResetDevice(usb_RootHub());
        usb_error_t pump = usb_HandleEvents();
        *int_mask = saved;
        CHECK("init.timer3_interrupt_is_system_error", error == USB_ERROR_SYSTEM,
              "ResetDevice with timer 3 interrupt enabled -> %d", error);
        CHECK("init.timer3_handle_events_is_system_error", pump == USB_ERROR_SYSTEM,
              "HandleEvents with timer 3 interrupt enabled -> %d", pump);
    }
    usb_Cleanup();

    DONE();
    return 0;
}

/*
 * T-intr / T-frame / T-isoc (host role):
 *  - interrupt IN endpoints with bInterval 1, 8, 32, 255: the reported interval
 *    (D20: rounded down to a power of two) and the polling gaps the peer sees
 *  - usb_GetFrameNumber while attached (D18, R4)
 *  - USB_INIT_FLSZ_0 with an interrupt endpoint (D15: documented SCHEDULE_FULL)
 *  - an isochronous endpoint in alternate setting 0 (D4)
 */
#include "usbtest.h"

#define EPS 4
static const uint8_t expect_interval[EPS] = { 1, 8, 32, 128 };

static usb_device_t device;
static volatile bool enabled, disconnected;
static uint8_t config[128];
static uint8_t buffers[EPS][8];
static unsigned completions[EPS];
static bool stop;
static unsigned resched;

static usb_error_t handler(usb_event_t event, void *event_data, usb_callback_data_t *data) {
    (void)data;
    if (event == USB_DEVICE_CONNECTED_EVENT) {
        usb_ResetDevice(event_data);
    } else if (event == USB_DEVICE_ENABLED_EVENT) {
        device = event_data;
        enabled = true;
    } else if (event == USB_DEVICE_DISCONNECTED_EVENT) {
        disconnected = true;
    }
    return USB_SUCCESS;
}

static usb_error_t on_poll(usb_endpoint_t endpoint, usb_transfer_status_t status,
                           size_t transferred, usb_transfer_data_t *data) {
    (void)transferred;
    unsigned i = (unsigned)data;
    if (status != USB_TRANSFER_COMPLETED || stop) {
        return USB_SUCCESS;
    }
    completions[i]++;
    if (!resched) {
        return USB_SUCCESS;
    }
    return usb_ScheduleInterruptTransfer(endpoint, buffers[i], 8, on_poll, data);
}

static bool plug(const char *model) {
    enabled = disconnected = false;
    REQUEST_ARG("plug", "%s", model);
    return usbtest_wait(&enabled, 3000) == USB_SUCCESS;
}

static void unplug(void) {
    REQUEST("unplug");
    usbtest_wait(&disconnected, 1000);
}

static usb_error_t configure(void) {
    size_t length = usb_GetConfigurationDescriptorTotalLength(device, 0);
    usb_error_t error = usb_GetDescriptor(device, USB_CONFIGURATION_DESCRIPTOR, 0, config,
                                          length < sizeof(config) ? length : sizeof(config), &length);
    return error ? error : usb_SetConfiguration(device, (usb_configuration_descriptor_t *)config, length);
}

int main(void) {
    NOTE("start");
    usbtest_stopwatch_start();
    usb_error_t error;

    /* --- interrupt endpoints and frame number --- */
    usb_Init(handler, NULL, NULL, USB_DEFAULT_INIT_FLAGS);
    if (!plug("intr")) {
        FAIL("intr.configured", "device never enabled");
        DONE();
        return 0;
    }
    error = configure();
    CHECK("intr.configured", error == USB_SUCCESS, "-> %d", error);
    {
        bool ok = true;
        for (unsigned i = 0; i < EPS; i++) {
            usb_endpoint_t ep = usb_GetDeviceEndpoint(device, 0x81 + i);
            uint8_t interval = ep ? usb_GetEndpointInterval(ep) : 0;
            NOTE("ep %02X interval %u", 0x81 + i, interval);
            ok &= interval == expect_interval[i];
        }
        CHECK("intr.interval_rounding", ok, "intervals not rounded down to powers of two");
    }
    unsigned eps = usbtest_param("eps", EPS);
    resched = usbtest_param("resched", 1);
    for (unsigned i = 0; i < eps; i++) {
        usb_ScheduleInterruptTransfer(usb_GetDeviceEndpoint(device, 0x81 + i), buffers[i], 8,
                                      on_poll, (usb_transfer_data_t *)i);
    }
    {
        /* while polling runs: the frame number, sampled for 500 ms */
        unsigned low_bits = 0;
        uint32_t start = usb_GetCycleCounter();
        unsigned f0 = usb_GetFrameNumber();
        while (usbtest_ms_since(start) < 500) {
            low_bits |= usb_GetFrameNumber() & 7;
            usb_HandleEvents();
        }
        unsigned frames = ((usb_GetFrameNumber() - f0) & 0x3FFF) >> 3;
        NOTE("frame number advanced %u frames in 500 ms; low 3 bits seen %u", frames, low_bits);
        CHECK("frame.advances_once_per_ms", frames >= 499 && frames <= 502, "%u frames in 500 ms", frames);
        CHECK("frame.low_bits_zero_at_full_speed", low_bits == 0,
              "usb_GetFrameNumber low 3 bits non-zero (%u) at full speed", low_bits);
    }
    usbtest_pump(500);
    stop = true;
    NOTE("completions %u %u %u %u", completions[0], completions[1], completions[2], completions[3]);
    /* 1 s of polling: ~1000, ~125, ~31, ~7 */
    CHECK("intr.transfers_complete", completions[0] > 900 && completions[1] > 110 &&
          completions[2] > 25 && completions[3] > 5, "completions %u %u %u %u",
          completions[0], completions[1], completions[2], completions[3]);
    unplug();
    {
        /* The device's interrupt endpoints are unlinked again, so polling
         * must skip the empty periodic list (PF1): about 300 cycles rather
         * than the 18700 of a full walk. */
        usbtest_pump(20);
        TIME_BEGIN(p);
        usb_PollTransfers();
        uint32_t cycles = usbtest_now() - p_start - usbtest_read_cost;
        METRIC("events/poll_transfers_after_intr_unplug", cycles, "cycles");
        CHECK("intr.poll_skips_empty_periodic_list", cycles < 5000,
              "usb_PollTransfers took %lu cycles after the interrupt endpoints went away",
              (unsigned long)cycles);
    }
    usb_Cleanup();

    /* --- USB_INIT_FLSZ_0: no periodic schedule --- */
    error = usb_Init(handler, NULL, NULL, USB_USE_OS_HEAP | USB_INIT_FLSZ_0 | USB_INIT_ASST_1);
    CHECK("intr.flsz0_init", error == USB_SUCCESS, "-> %d", error);
    if (plug("intr")) {
        error = configure();
        CHECK("intr.flsz0_set_configuration_is_schedule_full", error == USB_ERROR_SCHEDULE_FULL,
              "SetConfiguration with an interrupt endpoint -> %d", error);
        /* F11 returns the endpoint's error from deeper in the parse: the
         * device must still answer on its default control pipe. */
        {
            static uint8_t desc[18];
            size_t got = 0;
            error = usb_GetDescriptor(device, USB_DEVICE_DESCRIPTOR, 0, desc, sizeof(desc), &got);
            CHECK("intr.flsz0_device_usable_after_failure", error == USB_SUCCESS && got == sizeof(desc),
                  "GET_DESCRIPTOR -> %d, %u bytes", error, (unsigned)got);
        }
        unplug();
    }
    usb_Cleanup();

    /* --- isochronous endpoint in alternate setting 0 --- */
    usb_Init(handler, NULL, NULL, USB_DEFAULT_INIT_FLAGS);
    if (plug("isoc")) {
        error = configure();
        CHECK("isoc.set_configuration_with_isoc_in_alt0", error == USB_SUCCESS,
              "SetConfiguration -> %d (bulk endpoints unusable as a result)", error);
        unplug();
    }
    usb_Cleanup();
    DONE();
    return 0;
}

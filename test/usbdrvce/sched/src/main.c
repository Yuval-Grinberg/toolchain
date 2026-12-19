/*
 * Phase 3c BW-sched (host role): the periodic bandwidth bookkeeping of
 * _ScheduleEndpoint / _CleanupEndpoint, observed through usb_SetConfiguration.
 *
 * The program writes its own configuration descriptors (the peer only has
 * to accept SET_CONFIGURATION 1). The library creates a configuration's
 * endpoints one by one and stops at the first that does not fit, so
 * usb_SetConfiguration succeeds exactly when all of them fit. Every attempt
 * starts on a freshly plugged device: replacing endpoints with another
 * configuration cannot be used to clear, because replaced bulk endpoints
 * were not freed until the device went away (B23, checked below). No
 * transfers are scheduled: nothing is polled.
 *
 * Library model (usbdrvce.s): a slot holds FS_SBP_PER_FRAME = 4617
 * full-speed stuffed bit pairs (90 % of a frame, USB 2.0 §5.11.3); an
 * endpoint costs 4*bytes + 54 at full speed, 32*bytes + 348 (IN) or 350
 * (OUT) at low speed, in every slot of its interval, placed at the least
 * loaded offset. scenarios.py (_sched_post_check) compares the figures
 * with that model.
 *
 * Param "low" (0/1): the peer is a low-speed device.
 */
#include "usbtest.h"

#include <string.h>

#define MAX_EPS 30

static usb_device_t device;
static volatile bool enabled, disconnected;
static uint8_t cfg[9 + 9 + MAX_EPS * 7];
static bool low;
static unsigned free_list64;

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

static unsigned pool_free64(void) {
    unsigned n = 0;
    const uint8_t *p = *(const uint8_t **)free_list64;
    while (!((unsigned)p & 1) && n < 4096) {
        p = *(const uint8_t *const *)p;
        n++;
    }
    return n;
}

static bool plug(void) {
    enabled = false;
    REQUEST_ARG("plug", "%s", low ? "low" : "full");
    return usbtest_wait(&enabled, 3000) == USB_SUCCESS;
}

static unsigned replugs;

static bool replug(void) {
    disconnected = false;
    REQUEST("unplug");
    usbtest_wait(&disconnected, 1000);
    replugs++;
    return plug();
}

static uint8_t address(unsigned i, bool out) {
    return out ? 0x01 + i : i < 15 ? 0x81 + i : 0x01 + (i - 15);
}

/* n endpoints of type `type`, max packet size mps (the last one last_mps),
 * bInterval interval; IN on 0x81.. then OUT on 0x01.., or all OUT. */
static usb_error_t set(unsigned n, uint8_t type, unsigned mps, unsigned last_mps,
                       uint8_t interval, bool out) {
    size_t length = 9 + 9 + n * 7;
    uint8_t *p = cfg;
    *p++ = 9; *p++ = USB_CONFIGURATION_DESCRIPTOR; *p++ = length; *p++ = length >> 8;
    *p++ = 1; *p++ = 1; *p++ = 0; *p++ = 0x80; *p++ = 50;
    *p++ = 9; *p++ = USB_INTERFACE_DESCRIPTOR; *p++ = 0; *p++ = 0; *p++ = n;
    *p++ = 0xFF; *p++ = 0; *p++ = 0; *p++ = 0;
    for (unsigned i = 0; i < n; i++) {
        unsigned size = i + 1 == n ? last_mps : mps;
        *p++ = 7; *p++ = USB_ENDPOINT_DESCRIPTOR; *p++ = address(i, out);
        *p++ = type; *p++ = size; *p++ = size >> 8; *p++ = interval;
    }
    return usb_SetConfiguration(device, (usb_configuration_descriptor_t *)cfg, length);
}

/* Do n interrupt endpoints fit on a fresh device? */
static bool fits(unsigned n, unsigned mps, unsigned last_mps, uint8_t interval, bool out) {
    return replug() && set(n, USB_INTERRUPT_TRANSFER, mps, last_mps, interval, out) == USB_SUCCESS;
}

/* The most endpoints of size mps that fit, up to max. */
static unsigned capacity(unsigned max, unsigned mps, uint8_t interval, bool out) {
    unsigned n = 0;
    while (n < max && fits(n + 1, mps, mps, interval, out)) {
        n++;
    }
    return n;
}

/* The largest size for one more endpoint after `full` endpoints of `mps`
 * (0: not even a zero-length one), by bisection. */
static unsigned edge(unsigned full, unsigned mps, bool out) {
    int lo = -1, hi = (int)mps + 1;  /* lo fits, hi does not */
    while (hi - lo > 1) {
        int mid = (lo + hi) / 2;
        if (fits(full + 1, mps, mid, 1, out)) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    return lo < 0 ? 0 : (unsigned)lo;
}

int main(void) {
    char id[64];
    NOTE("start");
    low = usbtest_param("low", 0);
    free_list64 = usbtest_param("sym_freeList64Align256", 0);
    usb_Init(handler, NULL, NULL, USB_DEFAULT_INIT_FLAGS);
    CHECK("sched.enabled", plug(), "device never enabled");
    if (!enabled) {
        usb_Cleanup();
        DONE();
        return 0;
    }
    const char *speed = low ? "ls" : "fs";
    unsigned top = low ? 8 : 64;

    /* B24: the endpoint that does not fit must not stay in the device's
     * endpoint table, and freeing it must not take budget it never had. */
    {
        unsigned n = 0, present = 0;
        while (n < MAX_EPS && fits(n + 1, top, top, 1, false)) {
            n++;
        }
        /* now the device holds a configuration that failed at endpoint n+1 */
        for (unsigned i = 0; i < MAX_EPS; i++) {
            usb_endpoint_t ep = usb_GetDeviceEndpoint(device, address(i, false));
            present += ep && usb_GetEndpointTransferType(ep) == USB_INTERRUPT_TRANSFER;
        }
        CHECK("sched.unscheduled_endpoint_not_left", present == n,
              "%u interrupt endpoints present after %u fitted", present, n);
        unsigned again = capacity(MAX_EPS, top, 1, false);
        CHECK("sched.budget_intact_after_failures", again == n,
              "capacity %u after failed configurations, was %u", again, n);
    }

    /* the figures, each from fresh devices */
    unsigned per_slot_in = capacity(MAX_EPS, top, 1, false);
    unsigned per_slot_out = capacity(15, top, 1, true);
    unsigned edge_in = edge(per_slot_in, top, false);
    unsigned edge_out = edge(per_slot_out, top, true);
    unsigned interval2 = capacity(MAX_EPS, top, 2, false);
    unsigned interval4 = capacity(MAX_EPS, top, 4, false);
    sprintf(id, "%s %u %u %u %u %u %u", speed, per_slot_in, per_slot_out, edge_in, edge_out,
            interval2, interval4);
    NOTE("sched %s (%u replugs)", id, replugs);
    REQUEST_ARG("sched", "%s", id);

    /* B23: endpoints replaced by a new configuration are freed while the
     * device stays connected (here: 5 bulk endpoints replaced, 300 ms of
     * events later). */
    if (free_list64 && replug()) {
        set(MAX_EPS, USB_BULK_TRANSFER, top, top, 0, false);
        unsigned before = pool_free64();
        set(5, USB_INTERRUPT_TRANSFER, top, top, 8, false);
        usbtest_pump(300);
        unsigned after = pool_free64();
        CHECK("sched.replaced_endpoints_freed", after == before,
              "64-byte blocks free %u, %u before replacing 5 endpoints", after, before);
    }
    usb_Cleanup();
    DONE();
    return 0;
}

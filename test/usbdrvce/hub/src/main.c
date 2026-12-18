/*
 * T-hub: devices behind a full-speed hub.
 * Audit items B4 (port change lost between GET_STATUS and CLEAR_FEATURE),
 * D10 (reset behind a hub), D11 (DisableDevice on a hub child) and D27
 * (hubs with more than 7 ports).
 *
 * The peer gives each downstream device idProduct 0x1000 + its port number,
 * so the program can tell children apart without a port-number API.
 */
#include "usbtest.h"

#include <stdio.h>
#include <string.h>

#define MAX_RECORDS 24
#define CHILD_PID(port) (0x1000 + (port))

struct record {
    usb_device_t device;
    uint16_t pid;
    bool enabled, configured, disconnected, failed;
    uint8_t enables;
};

static struct record records[MAX_RECORDS];
static uint8_t record_count;
static volatile uint8_t connects, enables, disconnects;
static uint8_t configure_buffer[256];

static struct record *find(usb_device_t device) {
    for (uint8_t i = 0; i < record_count; i++) {
        if (records[i].device == device) {
            return &records[i];
        }
    }
    return NULL;
}

static usb_error_t handler(usb_event_t event, void *event_data, usb_callback_data_t *data) {
    usb_device_t device = event_data;
    struct record *rec;
    (void)data;
    switch (event) {
        case USB_DEVICE_CONNECTED_EVENT:
            connects++;
            if (record_count < MAX_RECORDS) {
                rec = &records[record_count++];
                memset(rec, 0, sizeof(*rec));
                rec->device = usb_RefDevice(device);
            }
            usb_ResetDevice(device);
            break;
        case USB_DEVICE_ENABLED_EVENT:
            enables++;
            if ((rec = find(device))) {
                rec->enabled = true;
                rec->configured = false;
                rec->enables++;
            }
            break;
        case USB_DEVICE_DISCONNECTED_EVENT:
            disconnects++;
            if ((rec = find(device))) {
                rec->disconnected = true;
            }
            break;
        default:
            break;
    }
    return USB_SUCCESS;
}

static void forget_all(void) {
    for (uint8_t i = 0; i < record_count; i++) {
        usb_UnrefDevice(records[i].device);
    }
    record_count = 0;
    connects = enables = disconnects = 0;
}

/* Read descriptors and set configuration 1 (blocking; from the main loop). */
static void configure(struct record *rec) {
    usb_device_descriptor_t desc;
    size_t length, total;
    usb_error_t error;
    rec->configured = true;
    error = usb_GetDeviceDescriptor(rec->device, &desc, sizeof(desc), &length);
    if (error != USB_SUCCESS || length != sizeof(desc)) {
        NOTE("device descriptor failed (%d, %u)", error, (unsigned)length);
        rec->failed = true;
        return;
    }
    rec->pid = desc.idProduct;
    total = usb_GetConfigurationDescriptorTotalLength(rec->device, 0);
    if (total == 0 || total > sizeof(configure_buffer)) {
        NOTE("bad total length %u for %04X", (unsigned)total, rec->pid);
        rec->failed = true;
        return;
    }
    error = usb_GetConfigurationDescriptor(rec->device, 0,
                                           (usb_configuration_descriptor_t *)configure_buffer,
                                           total, &length);
    if (error == USB_SUCCESS) {
        error = usb_SetConfiguration(rec->device,
                                     (usb_configuration_descriptor_t *)configure_buffer, length);
    }
    if (error != USB_SUCCESS) {
        NOTE("configure %04X failed (%d)", rec->pid, error);
        rec->failed = true;
    }
}

static void service(void) {
    usb_HandleEvents();
    for (uint8_t i = 0; i < record_count; i++) {
        struct record *rec = &records[i];
        if (rec->enabled && !rec->configured && !rec->disconnected) {
            configure(rec);
        }
    }
}

static struct record *by_pid(uint16_t pid) {
    for (uint8_t i = record_count; i--;) {
        if (records[i].pid == pid && !records[i].disconnected) {
            return &records[i];
        }
    }
    return NULL;
}

static struct record *hub_record(void) {
    for (uint8_t i = 0; i < record_count; i++) {
        if (!records[i].disconnected && usb_GetDeviceFlags(records[i].device) & USB_IS_HUB) {
            return &records[i];
        }
    }
    return NULL;
}

static uint8_t live_configured(void) {
    uint8_t n = 0;
    for (uint8_t i = 0; i < record_count; i++) {
        n += records[i].configured && !records[i].failed && !records[i].disconnected;
    }
    return n;
}

/* Service events until `pid` is configured (or, with pid 0, until `count` devices are). */
static bool wait_configured(uint16_t pid, uint8_t count, uint32_t timeout_ms) {
    uint32_t start = usb_GetCycleCounter();
    do {
        service();
        if (pid ? by_pid(pid) != NULL : live_configured() >= count) {
            return true;
        }
    } while (usbtest_ms_since(start) < timeout_ms);
    return false;
}

static void serve_for(uint32_t ms) {
    uint32_t start = usb_GetCycleCounter();
    while (usbtest_ms_since(start) < ms) {
        service();
    }
}

static bool loopback(struct record *rec, uint8_t seed) {
    uint8_t out[64], in[64];
    size_t transferred = 0;
    usb_endpoint_t ep_out = usb_GetDeviceEndpoint(rec->device, 0x02);
    usb_endpoint_t ep_in = usb_GetDeviceEndpoint(rec->device, 0x81);
    if (!ep_out || !ep_in) {
        return false;
    }
    for (uint8_t i = 0; i < sizeof(out); i++) {
        out[i] = seed + i;
    }
    if (usb_BulkTransfer(ep_out, out, sizeof(out), 3, &transferred) != USB_SUCCESS ||
        transferred != sizeof(out)) {
        return false;
    }
    memset(in, 0, sizeof(in));
    if (usb_BulkTransfer(ep_in, in, sizeof(in), 3, &transferred) != USB_SUCCESS ||
        transferred != sizeof(in)) {
        return false;
    }
    return memcmp(in, out, sizeof(in)) == 0;
}

/* Count live records that were connected but never enabled or configured. */
static uint8_t phantoms(void) {
    uint8_t n = 0;
    for (uint8_t i = 0; i < record_count; i++) {
        n += !records[i].disconnected && !records[i].configured;
    }
    return n;
}

/* leave_test, if not NULL: the last port's device then leaves, and the
 * library must report it. */
static void big_hub(const char *name, const char *test, uint16_t child_pid,
                    const char *leave_test) {
    bool ok;
    char request[24];
    struct record *last;
    REQUEST_ARG("plug", "%s", name);
    ok = wait_configured(child_pid, 0, 3000);
    NOTE("%s: %u connects, %u enables, hub %s", name, connects, enables,
         hub_record() ? "configured" : "missing");
    CHECK(test, ok, "child %04X not configured (%u devices)", child_pid, live_configured());
    if (leave_test) {
        last = ok ? by_pid(child_pid) : NULL;
        if (last) {
            uint32_t start = usb_GetCycleCounter();
            sprintf(request, "disconnect %u", child_pid - CHILD_PID(0));
            REQUEST_ARG("hub", "%s", request);
            while (!last->disconnected && usbtest_ms_since(start) < 1000) {
                service();
            }
        }
        CHECK(leave_test, last && last->disconnected, "%s",
              last ? "no DISCONNECTED for the last port" : "skipped: not configured");
    }
    REQUEST("unplug");
    serve_for(100);
    forget_all();
}

int main(void) {
    struct record *hub, *one, *three, *two;
    usb_error_t error;
    uint32_t start, reset_ms;
    uint8_t before;

    NOTE("start");
    usb_Init(handler, NULL, NULL, USB_DEFAULT_INIT_FLAGS);

    /* --- 4-port hub, devices on ports 1 and 3 --- */
    REQUEST_ARG("plug", "%s", "hub4");
    CHECK("hub.enumerated", wait_configured(0, 3, 3000), "%u configured, %u connects",
          live_configured(), connects);
    hub = hub_record();
    one = by_pid(CHILD_PID(1));
    three = by_pid(CHILD_PID(3));
    CHECK("hub.is_hub_flag", hub != NULL, "no device with USB_IS_HUB");
    CHECK("hub.children_found", one && three, "port1 %p port3 %p", (void *)one, (void *)three);
    if (!hub || !one || !three) {
        DONE();
        usb_Cleanup();
        return 0;
    }
    CHECK("hub.children_parent",
          usb_GetDeviceHub(one->device) == hub->device &&
          usb_GetDeviceHub(three->device) == hub->device &&
          usb_GetDeviceHub(hub->device) == usb_RootHub(), "wrong parent");
    CHECK("hub.addresses_distinct",
          usb_GetDeviceAddress(hub->device) != usb_GetDeviceAddress(one->device) &&
          usb_GetDeviceAddress(one->device) != usb_GetDeviceAddress(three->device) &&
          usb_GetDeviceAddress(one->device) && usb_GetDeviceAddress(three->device),
          "addresses %u %u %u", usb_GetDeviceAddress(hub->device),
          usb_GetDeviceAddress(one->device), usb_GetDeviceAddress(three->device));
    CHECK("hub.child_bulk", loopback(one, 1) && loopback(three, 3), "loopback failed");

    /* Hot plug behind the hub. */
    REQUEST_ARG("hub", "%s", "connect 2");
    CHECK("hub.hotplug_connect", wait_configured(CHILD_PID(2), 0, 1000), "port 2 not configured");
    two = by_pid(CHILD_PID(2));
    CHECK("hub.hotplug_bulk", two && loopback(two, 2), "loopback failed");
    REQUEST_ARG("hub", "%s", "disconnect 3");
    start = usb_GetCycleCounter();
    while (!three->disconnected && usbtest_ms_since(start) < 1000) {
        service();
    }
    CHECK("hub.hotplug_disconnect", three->disconnected, "no DISCONNECTED for port 3");

    /* Reset an enabled child. Placed after the hot-plug checks: on master it
     * leaves the hub's reset queue blocked (B16). D10: behind a hub, the reset is asynchronous. */
    before = one->enables;
    start = usb_GetCycleCounter();
    error = usb_ResetDevice(one->device);
    reset_ms = usbtest_ms_since(start);
    CHECK("hub.reset_child_is_async", error == USB_SUCCESS && reset_ms < 5,
          "-> %d after %lu ms", error, (unsigned long)reset_ms);
    start = usb_GetCycleCounter();
    while (one->enables == before && usbtest_ms_since(start) < 1000) {
        service();
    }
    CHECK("hub.reset_child_reenabled", one->enables != before, "no ENABLED after reset");
    serve_for(50);
    /* Without a new ENABLED the device keeps a stale address, and a bulk
     * transfer to it would hit B10 (a retry hangs): don't try. */
    CHECK("hub.child_bulk_after_reset", one->enables != before && loopback(one, 0x11),
          "%s", one->enables != before ? "loopback failed" : "skipped: not re-enabled");

    /* D11: only the root port's device can be disabled. */
    error = two ? usb_DisableDevice(two->device) : USB_ERROR_NO_DEVICE;
    CHECK("hub.disable_child_not_supported", error == USB_ERROR_NOT_SUPPORTED, "-> %d", error);

    /* B4: the device on port 4 leaves right after the hub reports it. */
    REQUEST_ARG("hub", "%s", "bounce 4");
    serve_for(1000);
    CHECK("hub.bounce_not_lost", phantoms() == 0, "%u device(s) stuck as connected", phantoms());

    /* B4 on a port with a device: port 1's device leaves, and another one
     * arrives right after the hub reports the disconnect. */
    REQUEST_ARG("hub", "%s", "swap 1");
    CHECK("hub.swap_not_lost", wait_configured(0x1101, 0, 1500) && one->disconnected,
          "%s", one->disconnected ? "the new device on port 1 was never configured"
                                  : "no DISCONNECTED for the old device");

    /* Unplugging the hub takes its children with it. */
    REQUEST("unplug");
    serve_for(100);
    before = 0;
    for (uint8_t i = 0; i < record_count; i++) {
        before += !records[i].disconnected;
    }
    CHECK("hub.unplug_disconnects_children", before == 0, "%u device(s) still connected", before);
    forget_all();

    /* D27: hubs with more than 7 ports. */
    big_hub("hub7", "hub.seven_ports", CHILD_PID(7), "hub.seven_ports_last_leaves");
    big_hub("hub8", "hub.eight_ports", CHILD_PID(8), NULL);
    big_hub("hub15", "hub.fifteen_ports", CHILD_PID(15), NULL);

    usb_Cleanup();
    DONE();
    return 0;
}

/*
 * T-enum: host-side enumeration on the root port.
 * Audit items D9 (address after disable), D10 (reset blocking), D11, B1/R2
 * (address exhaustion after many re-plugs).
 */
#include "usbtest.h"

#define REPLUGS 140

static usb_device_t device;
static volatile bool connected, enabled, disabled, disconnected;
static uint8_t enabled_count;
static uint32_t reset_ms;

static usb_error_t handler(usb_event_t event, void *event_data, usb_callback_data_t *data) {
    (void)data;
    switch (event) {
        case USB_DEVICE_CONNECTED_EVENT: {
            uint32_t start = usb_GetCycleCounter();
            connected = true;
            device = event_data;
            usb_ResetDevice(device);
            reset_ms = usbtest_ms_since(start);
            break;
        }
        case USB_DEVICE_ENABLED_EVENT:
            enabled = true;
            enabled_count++;
            device = event_data;
            break;
        case USB_DEVICE_DISABLED_EVENT:
            disabled = true;
            break;
        case USB_DEVICE_DISCONNECTED_EVENT:
            disconnected = true;
            device = NULL;
            break;
        default:
            break;
    }
    return USB_SUCCESS;
}

static void clear_flags(void) {
    connected = enabled = disabled = disconnected = false;
}

int main(void) {
    NOTE("start");
    usb_error_t error;
    uint8_t address;
    unsigned i, ok;

    usb_Init(handler, NULL, NULL, USB_DEFAULT_INIT_FLAGS);
    REQUEST("plug");

    error = usbtest_wait(&enabled, 3000);
    CHECK("enum.enabled", error == USB_SUCCESS && device, "no ENABLED event (%d)", error);
    if (!enabled) {
        DONE();
        usb_Cleanup();
        return 0;
    }
    address = usb_GetDeviceAddress(device);
    NOTE("address %u speed %d flags %02X", address, usb_GetDeviceSpeed(device),
         usb_GetDeviceFlags(device));
    CHECK("enum.address_assigned", address >= 1 && address <= 127, "address %u", address);
    CHECK("enum.speed_full", usb_GetDeviceSpeed(device) == USB_SPEED_FULL, "speed %d",
          usb_GetDeviceSpeed(device));
    CHECK("enum.root_hub_parent", usb_GetDeviceHub(device) == usb_RootHub(), "hub %p",
          (void *)usb_GetDeviceHub(device));
    /* D10: documented as asynchronous; on the root port it busy-waits. */
    NOTE("usb_ResetDevice on root port blocked %lu ms", (unsigned long)reset_ms);
    CHECK("enum.reset_is_async", reset_ms < 5, "usb_ResetDevice blocked %lu ms",
          (unsigned long)reset_ms);

    /* B16 on the root port: reset a device that is already enabled. */
    {
        usb_device_descriptor_t desc;
        size_t length = 0;
        clear_flags();
        error = usb_ResetDevice(device);
        usbtest_wait(&enabled, 1000);
        CHECK("enum.rereset_enabled", error == USB_SUCCESS && enabled,
              "-> %d, enabled %d, disabled %d", error, enabled, disabled);
        /* Not re-enabled means a stale address: a request would hit B10. */
        error = device && enabled ? usb_GetDeviceDescriptor(device, &desc, sizeof(desc), &length)
                                  : USB_ERROR_NO_DEVICE;
        CHECK("enum.descriptor_after_rereset", error == USB_SUCCESS && length == sizeof(desc),
              "-> %d, %u bytes, address %u", error, (unsigned)length,
              device ? usb_GetDeviceAddress(device) : 0);
    }

    /* D9: "the address ... or 0 if disabled". */
    usb_RefDevice(device);
    clear_flags();
    error = usb_DisableDevice(device);
    CHECK("enum.disable_root_child", error == USB_SUCCESS, "usb_DisableDevice -> %d", error);
    usbtest_wait(&disabled, 500);
    CHECK("enum.disabled_event", disabled, "no DISABLED event");
    address = usb_GetDeviceAddress(device);
    CHECK("enum.address_zero_after_disable", address == 0, "address %u after disable", address);
    usb_UnrefDevice(device);

    /* Re-enable through a reset, then re-plug many times (B1). The flags are
     * cleared before each request: in the hardware mode the replug, and the
     * events, happen while the request waits for [enter]. */
    ok = 0;
    for (i = 0; i < REPLUGS; i++) {
        clear_flags();
        REQUEST("replug");
        if (usbtest_wait(&enabled, 2000) != USB_SUCCESS) {
            NOTE("enumeration %u did not finish", i);
            break;
        }
        ok++;
    }
    NOTE("%u of %u re-plugs enumerated, last address %u", ok, REPLUGS,
         device ? usb_GetDeviceAddress(device) : 0);
    CHECK("enum.replug_140_times", ok == REPLUGS, "only %u of %u re-plugs enumerated", ok, REPLUGS);

    /* A failed SET_ADDRESS gives back the address it reserved (B1). After the
     * unplug the current address is free again, so the next enumeration that
     * succeeds must get it back. */
    {
        uint8_t before = device ? usb_GetDeviceAddress(device) : 0, after;
        clear_flags();
        REQUEST("unplug");
        usbtest_wait(&disconnected, 500);
        clear_flags();
        REQUEST_ARG("plug", "%s", "stall_set_address");
        usbtest_wait(&enabled, 1500);
        CHECK("enum.set_address_stall_not_enabled", !enabled, "ENABLED despite the STALL");
        REQUEST("unplug");
        usbtest_wait(&disconnected, 500);
        clear_flags();
        REQUEST_ARG("plug", "%s", "loopback");
        usbtest_wait(&enabled, 2000);
        after = enabled && device ? usb_GetDeviceAddress(device) : 0;
        NOTE("address before %u, after a failed SET_ADDRESS %u", before, after);
        CHECK("enum.address_released_after_failed_set_address", enabled && after == before,
              "address %u, expected %u again", after, before);
    }

    usb_Cleanup();
    DONE();
    return 0;
}

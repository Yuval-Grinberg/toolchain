/*
 * T-os: after usb_Cleanup and exit, the OS's own USB link still works (R5).
 *
 * The scenario launches this program twice:
 *   run 0: use the library, then usb_Cleanup and exit. Param "mode":
 *          0 = usb_Init and usb_Cleanup with nothing attached,
 *          1 = host role with a device enumerated and a bulk echo done,
 *          2 = device role, enumerated and configured by a scripted host,
 *          3 = nothing: no usb_Init (P-os control for the link timing).
 *   between runs, the runner unplugs the peer and sends the AppVar UOSLINK
 *          over the OS link (dusb), which only arrives if the OS can still
 *          talk USB.
 *   run 1: check that UOSLINK arrived with the expected contents.
 */
#include <string.h>
#include <fileioc.h>
#include <usbdrvce.h>

#include "usbtest.h"
#include "test_device.h"

static const char link_text[] = "usbdrvce os link";

static usb_device_t device;
static volatile bool enabled, configured;

static usb_error_t handler(usb_event_t event, void *event_data, usb_callback_data_t *data) {
    (void)data;
    if (event == USB_HOST_CONFIGURE_EVENT) {
        configured = true;
    } else if (event == USB_DEVICE_CONNECTED_EVENT) {
        usb_ResetDevice(event_data);
    } else if (event == USB_DEVICE_ENABLED_EVENT) {
        device = event_data;
        enabled = true;
    }
    return USB_SUCCESS;
}

static void host_session(void) {
    static uint8_t config[64];
    static uint8_t buffer[8];
    usb_error_t error;
    size_t length = 0, sent = 0, got = 0;

    REQUEST("plug");
    usbtest_wait(&enabled, 3000);
    CHECK("os.device_enabled", enabled, "no ENABLED event");
    if (!enabled) {
        return;
    }
    error = usb_GetConfigurationDescriptorTotalLength(device, 0) <= sizeof(config)
                ? usb_GetDescriptor(device, USB_CONFIGURATION_DESCRIPTOR, 0, config,
                                    sizeof(config), &length)
                : USB_ERROR_NO_MEMORY;
    if (error == USB_SUCCESS) {
        error = usb_SetConfiguration(device, (usb_configuration_descriptor_t *)config, length);
    }
    if (error == USB_SUCCESS) {
        memcpy(buffer, "echo os!", sizeof(buffer));
        error = usb_BulkTransfer(usb_GetDeviceEndpoint(device, 0x02), buffer, sizeof(buffer), 3,
                                 &sent);
    }
    if (error == USB_SUCCESS) {
        memset(buffer, 0, sizeof(buffer));
        error = usb_BulkTransfer(usb_GetDeviceEndpoint(device, 0x81), buffer, sizeof(buffer), 3,
                                 &got);
    }
    CHECK("os.host_echo", error == USB_SUCCESS && got == sizeof(buffer) &&
          !memcmp(buffer, "echo os!", sizeof(buffer)), "-> %d, %u bytes", error, (unsigned)got);
}

static void check_link(void) {
    uint8_t handle = ti_Open("UOSLINK", "r");
    size_t size;

    if (!handle) {
        FAIL("os.link_after_cleanup", "UOSLINK not found");
        return;
    }
    size = ti_GetSize(handle);
    CHECK("os.link_after_cleanup",
          size == sizeof(link_text) - 1 && !memcmp(ti_GetDataPtr(handle), link_text, size),
          "UOSLINK has %u bytes", (unsigned)size);
    ti_Close(handle);
    ti_Delete("UOSLINK");
}

int main(void) {
    unsigned run, mode;
    usb_error_t error;

    NOTE("start");
    run = usbtest_param("run", 0);
    mode = usbtest_param("mode", 0);
    if (run == 0 && mode == 3) {
        NOTE("library not used");
    } else if (run == 0) {
        error = usb_Init(handler, NULL, mode == 2 ? &standard : NULL, USB_DEFAULT_INIT_FLAGS);
        CHECK("os.init", error == USB_SUCCESS, "usb_Init -> %d", error);
        if (mode == 1) {
            host_session();
        } else if (mode == 2) {
            REQUEST("plug");
            usbtest_wait(&configured, 5000);
            CHECK("os.device_configured", configured, "no HOST_CONFIGURE event");
        } else {
            usbtest_pump(200);
        }
        usb_Cleanup();
    } else {
        check_link();
    }
    DONE();
    return 0;
}

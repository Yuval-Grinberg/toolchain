#include <usbdrvce.h>

#include <ti/flags.h>
#include <ti/getcsc.h>
#include <ti/screen.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The device to look for: the device_echo example. */
#define VENDOR_ID  0x1234
#define PRODUCT_ID 0xDE0C

/* How many times to try a transfer that has errors. */
#define ATTEMPTS 3

static void print(const char *text) {
    os_PutStrFull(text);
    os_NewLine();
}

/* [events] */
/* The device that is ready to use, or NULL. */
static usb_device_t ready;

static usb_error_t handle_event(usb_event_t event, void *event_data,
                                usb_callback_data_t *data) {
    (void)data;
    /* With a computer on the other end, the calculator is not the host. */
    if (usb_GetRole() & USB_ROLE_DEVICE) {
        return USB_SUCCESS;
    }
    switch (event) {
        case USB_DEVICE_CONNECTED_EVENT:
            /* A new device must be reset before it can be used. */
            return usb_ResetDevice(event_data);
        case USB_DEVICE_ENABLED_EVENT:
            /* The reset is done.  Let the main loop do the rest. */
            ready = event_data;
            break;
        case USB_DEVICE_DISCONNECTED_EVENT:
            if (ready == event_data) {
                ready = NULL;
            }
            break;
        default:
            break;
    }
    return USB_SUCCESS;
}
/* [events end] */

/* [configure] */
/* Checks that this is our device, configures it and finds its endpoints. */
static usb_error_t open_device(usb_device_t device, usb_endpoint_t *out, usb_endpoint_t *in) {
    static union {
        usb_device_descriptor_t device;
        usb_configuration_descriptor_t configuration;
        uint8_t bytes[256];
    } buffer;
    usb_error_t error;
    size_t length, offset;

    *out = *in = NULL;

    /* Never send data to a device you do not know: it could be a flash drive. */
    error = usb_GetDeviceDescriptor(device, &buffer.device, sizeof(buffer.device), &length);
    if (error != USB_SUCCESS) {
        return error;
    }
    if (length < sizeof(buffer.device) || buffer.device.idVendor != VENDOR_ID ||
        buffer.device.idProduct != PRODUCT_ID) {
        return USB_ERROR_NOT_SUPPORTED;
    }

    /* The configuration descriptor comes with all its interfaces and endpoints.
     * The library needs it whole. */
    length = usb_GetConfigurationDescriptorTotalLength(device, 0);
    if (length < sizeof(buffer.configuration) || length > sizeof(buffer)) {
        return USB_ERROR_NOT_SUPPORTED;
    }
    error = usb_GetConfigurationDescriptor(device, 0, &buffer.configuration, length, &length);
    if (error != USB_SUCCESS) {
        return error;
    }
    error = usb_SetConfiguration(device, &buffer.configuration, length);
    if (error != USB_SUCCESS) {
        return error;
    }

    /* Go through the descriptors for a bulk endpoint in each direction. */
    for (offset = 0; offset + 2 <= length && buffer.bytes[offset] >= 2;
         offset += buffer.bytes[offset]) {
        const usb_endpoint_descriptor_t *endpoint = (const void *)&buffer.bytes[offset];
        if (endpoint->bDescriptorType == USB_ENDPOINT_DESCRIPTOR &&
            endpoint->bmAttributes == USB_BULK_TRANSFER) {
            usb_endpoint_t *found = endpoint->bEndpointAddress & USB_DEVICE_TO_HOST ? in : out;
            *found = usb_GetDeviceEndpoint(device, endpoint->bEndpointAddress);
        }
    }
    return *out && *in ? USB_SUCCESS : USB_ERROR_NOT_SUPPORTED;
}
/* [configure end] */

/* [transfers] */
/* Sends a message and checks that the same bytes come back. */
static usb_error_t echo(usb_endpoint_t out, usb_endpoint_t in, const char *message) {
    /* A multiple of the maximum packet size (64), so it cannot overflow. */
    static uint8_t reply[64];
    static char request[64];
    size_t length = strlen(message), received;
    usb_error_t error;

    /* Transfers need their data in RAM.  In an app, constants are in flash. */
    memcpy(request, message, length);
    error = usb_BulkTransfer(out, request, length, ATTEMPTS, NULL);
    if (error == USB_SUCCESS) {
        /* This waits until the device answers or is unplugged. */
        error = usb_BulkTransfer(in, reply, sizeof(reply), ATTEMPTS, &received);
    }
    if (error == USB_SUCCESS && (received != length || memcmp(request, reply, length))) {
        error = USB_USER_ERROR; /* the first value that is ours to use */
    }
    return error;
}
/* [transfers end] */

/* [main] */
static void use_device(usb_device_t device) {
    usb_endpoint_t out, in;
    usb_error_t error;
    char text[27];

    error = open_device(device, &out, &in);
    if (error == USB_SUCCESS) {
        error = echo(out, in, "Hello from the calculator!");
    }
    if (error == USB_SUCCESS) {
        error = echo(out, in, "And hello again.");
    }

    if (error == USB_SUCCESS) {
        print("Echo OK");
    } else if (error == USB_ERROR_NO_DEVICE) {
        print("Unplugged too early");
    } else if (error == USB_ERROR_NOT_SUPPORTED) {
        print("Not an echo device");
    } else {
        sprintf(text, "USB error %u", (unsigned)error);
        print(text);
    }
}

int main(void) {
    usb_error_t error;

    /* Shells such as Cesium leave this off, and then os_NewLine does not scroll. */
    os_SetFlag(APP, AUTOSCROLL);
    os_ClrHomeFull();
    print("Plug in the echo device");
    print("CLEAR quits");

    error = usb_Init(handle_event, NULL, NULL, USB_DEFAULT_INIT_FLAGS);
    while (error == USB_SUCCESS && os_GetCSC() != sk_Clear) {
        error = usb_HandleEvents();
        if (error == USB_SUCCESS && ready) {
            /* Keep the handle valid, even if the device is unplugged now. */
            usb_device_t device = usb_RefDevice(ready);
            ready = NULL; /* use each device once */
            use_device(device);
            usb_UnrefDevice(device);
        }
    }
    usb_Cleanup(); /* always, even if usb_Init failed */

    if (error != USB_SUCCESS) {
        char text[27];
        sprintf(text, "USB error %u", (unsigned)error);
        print(text);
        while (!os_GetCSC());
    }
    return 0;
}
/* [main end] */

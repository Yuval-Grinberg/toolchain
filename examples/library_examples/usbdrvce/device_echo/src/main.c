#include <usbdrvce.h>

#include <ti/getcsc.h>
#include <ti/screen.h>

#include <stdint.h>
#include <stdio.h>

/* [descriptors] */
/* Endpoint addresses: a direction and a number from 1 to 4. */
#define ENDPOINT_OUT (USB_HOST_TO_DEVICE | 2)
#define ENDPOINT_IN  (USB_DEVICE_TO_HOST | 1)
#define PACKET_SIZE 64

/* The configuration descriptor is one block: the configuration, then its
 * interface, then the endpoints of that interface. */
static const struct {
    usb_configuration_descriptor_t configuration;
    usb_interface_descriptor_t interface;
    usb_endpoint_descriptor_t endpoints[2];
} configuration1 = {
    .configuration = {
        .bLength = sizeof(usb_configuration_descriptor_t),
        .bDescriptorType = USB_CONFIGURATION_DESCRIPTOR,
        .wTotalLength = sizeof(configuration1),
        .bNumInterfaces = 1,
        .bConfigurationValue = 1,
        .bmAttributes = USB_CONFIGURATION_ATTRIBUTES | USB_BUS_POWERED | USB_NO_REMOTE_WAKEUP,
        .bMaxPower = 100 / 2,
    },
    .interface = {
        .bLength = sizeof(usb_interface_descriptor_t),
        .bDescriptorType = USB_INTERFACE_DESCRIPTOR,
        .bNumEndpoints = 2,
        .bInterfaceClass = USB_VENDOR_SPECIFIC_CLASS,
    },
    .endpoints = {
        {
            .bLength = sizeof(usb_endpoint_descriptor_t),
            .bDescriptorType = USB_ENDPOINT_DESCRIPTOR,
            .bEndpointAddress = ENDPOINT_OUT,
            .bmAttributes = USB_BULK_TRANSFER,
            .wMaxPacketSize = PACKET_SIZE,
        },
        {
            .bLength = sizeof(usb_endpoint_descriptor_t),
            .bDescriptorType = USB_ENDPOINT_DESCRIPTOR,
            .bEndpointAddress = ENDPOINT_IN,
            .bmAttributes = USB_BULK_TRANSFER,
            .wMaxPacketSize = PACKET_SIZE,
        },
    },
};
static const usb_configuration_descriptor_t *const configurations[] = {
    &configuration1.configuration,
};

static const usb_string_descriptor_t langids = {
    .bLength = 4,
    .bDescriptorType = USB_STRING_DESCRIPTOR,
    .bString = { 0x0409 }, /* English (United States) */
};
static const usb_string_descriptor_t product = {
    .bLength = sizeof(L"Echo demo"),
    .bDescriptorType = USB_STRING_DESCRIPTOR,
    .bString = L"Echo demo",
};
static const usb_string_descriptor_t *const strings[] = { &product };

static const usb_device_descriptor_t device_descriptor = {
    .bLength = sizeof(usb_device_descriptor_t),
    .bDescriptorType = USB_DEVICE_DESCRIPTOR,
    .bcdUSB = 0x0200,
    .bMaxPacketSize0 = 64,
    .idVendor = 0x1234,  /* made-up IDs: do not release a program with them */
    .idProduct = 0xDE0C,
    .bcdDevice = 0x0100,
    .iProduct = 1,
    .bNumConfigurations = 1,
};

static const usb_standard_descriptors_t descriptors = {
    .device = &device_descriptor,
    .configurations = configurations,
    .langids = &langids,
    .numStrings = 1,
    .strings = strings,
};
/* [descriptors end] */

/* [transfers] */
static uint8_t buffer[PACKET_SIZE];

static usb_error_t received(usb_endpoint_t endpoint, usb_transfer_status_t status,
                            size_t transferred, usb_transfer_data_t *data);
static usb_error_t sent(usb_endpoint_t endpoint, usb_transfer_status_t status,
                        size_t transferred, usb_transfer_data_t *data);

/* Queues a transfer on the endpoint with this address. */
static usb_error_t queue(usb_device_t host, uint8_t address, size_t length,
                         usb_transfer_callback_t callback) {
    usb_error_t error = usb_ScheduleBulkTransfer(usb_GetDeviceEndpoint(host, address),
                                                 buffer, length, callback, NULL);
    /* The host just went away: not a problem, wait for it to come back. */
    return error == USB_ERROR_NO_DEVICE ? USB_SUCCESS : error;
}

/* The host sent a packet: send it back. */
static usb_error_t received(usb_endpoint_t endpoint, usb_transfer_status_t status,
                            size_t transferred, usb_transfer_data_t *data) {
    (void)data;
    /* Unplugged, or configured again.  Do not queue anything here: the next
     * USB_HOST_CONFIGURE_EVENT starts over with new endpoints. */
    if (status & USB_TRANSFER_CANCELLED) {
        return USB_SUCCESS;
    }
    if (status != USB_TRANSFER_COMPLETED) {
        /* The packet was lost: wait for the next one. */
        return queue(usb_GetEndpointDevice(endpoint), ENDPOINT_OUT, PACKET_SIZE, received);
    }
    return queue(usb_GetEndpointDevice(endpoint), ENDPOINT_IN, transferred, sent);
}

/* The host took the reply, or it was lost: wait for the next packet. */
static usb_error_t sent(usb_endpoint_t endpoint, usb_transfer_status_t status,
                        size_t transferred, usb_transfer_data_t *data) {
    (void)transferred;
    (void)data;
    if (status & USB_TRANSFER_CANCELLED) {
        return USB_SUCCESS;
    }
    return queue(usb_GetEndpointDevice(endpoint), ENDPOINT_OUT, PACKET_SIZE, received);
}
/* [transfers end] */

/* [events] */
static usb_error_t handle_event(usb_event_t event, void *event_data,
                                usb_callback_data_t *data) {
    (void)event_data;
    (void)data;
    /* The host selected our configuration, so the endpoints exist now.  This
     * can happen more than once, and each time all transfers are cancelled. */
    if (event == USB_HOST_CONFIGURE_EVENT) {
        usb_device_t host = usb_FindDevice(NULL, NULL, USB_SKIP_HUBS);
        return queue(host, ENDPOINT_OUT, PACKET_SIZE, received);
    }
    return USB_SUCCESS; /* the library answers the standard requests */
}
/* [events end] */

/* [main] */
int main(void) {
    usb_error_t error;

    os_ClrHomeFull();
    os_PutStrFull("USB echo, [clear] quits");

    error = usb_Init(handle_event, NULL, &descriptors, USB_DEFAULT_INIT_FLAGS);
    while (error == USB_SUCCESS && os_GetCSC() != sk_Clear) {
        error = usb_HandleEvents(); /* everything happens in here */
    }
    usb_Cleanup(); /* always, even if usb_Init failed */

    if (error != USB_SUCCESS) {
        char text[24];
        sprintf(text, "USB error %u", (unsigned)error);
        os_SetCursorPos(2, 0);
        os_PutStrFull(text);
        while (!os_GetCSC());
    }
    return 0;
}
/* [main end] */

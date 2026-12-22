/* The device the calculator presents in the device-role tests (dev, os):
 * VID 1234 PID DE0C, product "usbdrvce test", one configuration with a
 * vendor interface: bulk OUT 2 and bulk IN 1, 64 bytes each.  Before
 * usb_Init, test_device_endpoints(3) adds an interrupt IN endpoint 3 that
 * nothing uses: with three endpoints the library keeps one block per FIFO
 * (endpoint n <-> FIFO n-1); with two it gives each two blocks.
 * Include once per program: it defines the descriptors. */
#ifndef TEST_DEVICE_H
#define TEST_DEVICE_H

#include <usbdrvce.h>

static const usb_string_descriptor_t langids = {
    .bLength = 4,
    .bDescriptorType = USB_STRING_DESCRIPTOR,
    .bString = { 0x0409 },
};
static const usb_string_descriptor_t product = {
    .bLength = sizeof(L"usbdrvce test"),
    .bDescriptorType = USB_STRING_DESCRIPTOR,
    .bString = L"usbdrvce test",
};
static const usb_string_descriptor_t *const strings[] = { &product };

static struct {
    usb_configuration_descriptor_t configuration;
    usb_interface_descriptor_t interface;
    usb_endpoint_descriptor_t endpoints[3];
} configuration1 = {
    .configuration = {
        .bLength = sizeof(usb_configuration_descriptor_t),
        .bDescriptorType = USB_CONFIGURATION_DESCRIPTOR,
        .wTotalLength = sizeof(configuration1) - sizeof(usb_endpoint_descriptor_t),
        .bNumInterfaces = 1,
        .bConfigurationValue = 1,
        .bmAttributes = USB_BUS_POWERED | USB_NO_REMOTE_WAKEUP,
        .bMaxPower = 100 / 2,
    },
    .interface = {
        .bLength = sizeof(usb_interface_descriptor_t),
        .bDescriptorType = USB_INTERFACE_DESCRIPTOR,
        .bInterfaceNumber = 0,
        .bNumEndpoints = 2,
        .bInterfaceClass = USB_VENDOR_SPECIFIC_CLASS,
    },
    .endpoints = {
        {
            .bLength = sizeof(usb_endpoint_descriptor_t),
            .bDescriptorType = USB_ENDPOINT_DESCRIPTOR,
            .bEndpointAddress = USB_HOST_TO_DEVICE | 2,
            .bmAttributes = USB_BULK_TRANSFER,
            .wMaxPacketSize = 64,
        },
        {
            .bLength = sizeof(usb_endpoint_descriptor_t),
            .bDescriptorType = USB_ENDPOINT_DESCRIPTOR,
            .bEndpointAddress = USB_DEVICE_TO_HOST | 1,
            .bmAttributes = USB_BULK_TRANSFER,
            .wMaxPacketSize = 64,
        },
        {
            .bLength = sizeof(usb_endpoint_descriptor_t),
            .bDescriptorType = USB_ENDPOINT_DESCRIPTOR,
            .bEndpointAddress = USB_DEVICE_TO_HOST | 3,
            .bmAttributes = USB_INTERRUPT_TRANSFER,
            .wMaxPacketSize = 8,
            .bInterval = 10,
        },
    },
};

/* Presents n (2 or 3) endpoints: call before usb_Init. */
static inline void test_device_endpoints(unsigned n) {
    configuration1.interface.bNumEndpoints = n;
    configuration1.configuration.wTotalLength =
        sizeof(configuration1) - (3 - n) * sizeof(usb_endpoint_descriptor_t);
}
static const usb_configuration_descriptor_t *const configurations[] = {
    &configuration1.configuration,
};
static usb_device_descriptor_t device_descriptor = {
    .bLength = sizeof(usb_device_descriptor_t),
    .bDescriptorType = USB_DEVICE_DESCRIPTOR,
    .bcdUSB = 0x0200,
    .bMaxPacketSize0 = 64,
    .idVendor = 0x1234,
    .idProduct = 0xDE0C,
    .bcdDevice = 0x0100,
    .iProduct = 1,
    .bNumConfigurations = 1,
};
static const usb_standard_descriptors_t standard = {
    .device = &device_descriptor,
    .configurations = configurations,
    .langids = &langids,
    .numStrings = 1,
    .strings = strings,
};

#endif

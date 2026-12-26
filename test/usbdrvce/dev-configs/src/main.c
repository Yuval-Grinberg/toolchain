/*
 * T-dev-configs: a device with several configurations (B29).  The library
 * found only the first one in the list and refused the others.
 *
 * Host side: _dev_configs_script in scenarios.py, which mirrors the table.
 * The configurations use different endpoints, and the last one's value is not
 * its position.  In each, the program answers every packet on the OUT endpoint
 * with the same packet on the IN endpoint, its first byte replaced by the
 * value of the configuration the library reported.
 *
 *   vendor IN 0xC0/0x05  2 bytes, and the program ends
 */
#include "usbtest.h"

#include "test_device.h"

#define CONFIGS 3
#define MAX_EPS 3
#define PACKET 64
#define IDLE_MS 60000

/* The third endpoint of the last configuration is unused: with three the
 * library keeps one block per FIFO, with two it gives each two. */
static const struct { uint8_t value, n, eps[MAX_EPS]; } table[CONFIGS] = {
    { 1, 2, { USB_HOST_TO_DEVICE | 2, USB_DEVICE_TO_HOST | 1 } },
    { 2, 2, { USB_HOST_TO_DEVICE | 1, USB_DEVICE_TO_HOST | 2 } },
    { 7, 3, { USB_HOST_TO_DEVICE | 4, USB_DEVICE_TO_HOST | 3, USB_DEVICE_TO_HOST | 1 } },
};

static struct {
    usb_configuration_descriptor_t configuration;
    usb_interface_descriptor_t interface;
    usb_endpoint_descriptor_t endpoints[MAX_EPS];
} descriptors[CONFIGS];
static const usb_configuration_descriptor_t *const several_configurations[CONFIGS] = {
    &descriptors[0].configuration, &descriptors[1].configuration, &descriptors[2].configuration,
};
static const usb_standard_descriptors_t several_standard = {
    .device = &device_descriptor,
    .configurations = several_configurations,
    .langids = &langids,
    .numStrings = 1,
    .strings = strings,
};

static void build_descriptors(void) {
    for (uint8_t i = 0; i < CONFIGS; i++) {
        descriptors[i].configuration = configuration1.configuration;
        descriptors[i].configuration.bConfigurationValue = table[i].value;
        descriptors[i].configuration.wTotalLength = sizeof(usb_configuration_descriptor_t) +
            sizeof(usb_interface_descriptor_t) + table[i].n * sizeof(usb_endpoint_descriptor_t);
        descriptors[i].interface = configuration1.interface;
        descriptors[i].interface.bNumEndpoints = table[i].n;
        for (uint8_t e = 0; e < table[i].n; e++) {
            descriptors[i].endpoints[e] = configuration1.endpoints[0];
            descriptors[i].endpoints[e].bEndpointAddress = table[i].eps[e];
        }
    }
    device_descriptor.bNumConfigurations = CONFIGS;
}

/* The values reported by USB_HOST_CONFIGURE_EVENT, without repeats: a PC
 * selects the first configuration itself before the script does. */
static const uint8_t expected_order[] = { 1, 2, 7, 1, 7, 2, 1 };
static uint8_t order[16];
static volatile uint8_t order_count;
static volatile bool new_selection, finish;
static uint8_t selected;
static uint32_t last_request;
static uint8_t end_reply[2] = { 'O', 'K' };

static usb_endpoint_t out, in;
static uint8_t packet[PACKET];
static uint8_t schedule_errors;

static usb_error_t received(usb_endpoint_t endpoint, usb_transfer_status_t status,
                            size_t transferred, usb_transfer_data_t *data);

static void receive(void) {
    if (usb_ScheduleTransfer(out, packet, PACKET, received, NULL) != USB_SUCCESS) {
        schedule_errors++;
    }
}

static usb_error_t sent(usb_endpoint_t endpoint, usb_transfer_status_t status,
                        size_t transferred, usb_transfer_data_t *data) {
    (void)endpoint; (void)transferred; (void)data;
    if (status == USB_TRANSFER_COMPLETED) {
        receive();
    }
    return USB_SUCCESS;
}

static usb_error_t received(usb_endpoint_t endpoint, usb_transfer_status_t status,
                            size_t transferred, usb_transfer_data_t *data) {
    (void)endpoint; (void)data;
    /* Cancelled: the host selected another configuration. */
    if (status == USB_TRANSFER_COMPLETED) {
        packet[0] = selected;
        if (usb_ScheduleTransfer(in, packet, transferred, sent, NULL) != USB_SUCCESS) {
            schedule_errors++;
        }
    }
    return USB_SUCCESS;
}

static usb_error_t handler(usb_event_t event, void *event_data, usb_callback_data_t *data) {
    (void)data;
    USBTEST_EVENT(event);
    if (event == USB_DEFAULT_SETUP_EVENT) {
        const usb_control_setup_t *setup = event_data;
        last_request = usb_GetCycleCounter();
        if (setup->bmRequestType == (USB_DEVICE_TO_HOST | USB_VENDOR_REQUEST) &&
            setup->bRequest == 0x05 && setup->wLength == sizeof(end_reply)) {
            usb_ScheduleDefaultControlTransfer(usb_FindDevice(NULL, NULL, USB_SKIP_HUBS), setup,
                                               end_reply, NULL, NULL);
            finish = true;
            return USB_IGNORE;
        }
    } else if (event == USB_HOST_CONFIGURE_EVENT) {
        selected = ((const usb_configuration_descriptor_t *)event_data)->bConfigurationValue;
        if ((!order_count || order[order_count - 1] != selected) && order_count < sizeof(order)) {
            order[order_count++] = selected;
        }
        new_selection = true;
    }
    return USB_SUCCESS;
}

static void start_echo(void) {
    usb_device_t host = usb_FindDevice(NULL, NULL, USB_SKIP_HUBS);
    for (uint8_t i = 0; i < CONFIGS; i++) {
        if (table[i].value == selected) {
            out = usb_GetDeviceEndpoint(host, table[i].eps[0]);
            in = usb_GetDeviceEndpoint(host, table[i].eps[1]);
            if (!out || !in) {
                NOTE("configuration %u: endpoints %p %p", selected, (void *)out, (void *)in);
                schedule_errors++;
                return;
            }
            receive();
        }
    }
}

int main(void) {
    usb_error_t error;
    bool order_ok;
    build_descriptors();
    error = usb_Init(handler, NULL, &several_standard, USB_DEFAULT_INIT_FLAGS);
    CHECK("configs.init", error == USB_SUCCESS, "usb_Init -> %d", error);
    REQUEST("plug");
    last_request = usb_GetCycleCounter();
    while (!finish && usbtest_ms_since(last_request) < IDLE_MS) {
        usb_HandleEvents();
        if (new_selection) {
            new_selection = false;
            start_echo();
        }
    }
    usbtest_pump(100);
    CHECK("configs.host_finished", finish, "no end request from the host");
    order_ok = order_count == sizeof(expected_order);
    for (uint8_t i = 0; order_ok && i < order_count; i++) {
        order_ok = order[i] == expected_order[i];
    }
    CHECK("configs.events_in_order", order_ok, "%u events, first %u %u %u %u %u %u %u", order_count,
          order[0], order[1], order[2], order[3], order[4], order[5], order[6]);
    CHECK("configs.endpoints_usable", !schedule_errors, "%u errors", schedule_errors);
    usb_Cleanup();
    DONE();
    return 0;
}

/*
 * T-dev-desc: device-role control replies longer than one 64-byte packet
 * (B30).  The library's own GET_DESCRIPTOR answers used one DMA for all of
 * it, and on the calculator the host got only the first 64 bytes.
 *
 * Host side: _dev_desc_script in scenarios.py, which mirrors the lengths.
 *   configuration 2 (index 1)  81 bytes: read, never selected
 *   strings 2 to 5             64, 66, 128 and 254 bytes
 *   vendor IN 0xC0/0x04        200 bytes, answered here through
 *                              usb_ScheduleDefaultControlTransfer, 20 times
 *   vendor IN 0xC0/0x06        64 bytes, sent here by writing the registers:
 *                              the "probe" notes show when they change
 *   vendor IN 0xC0/0x05        2 bytes, and the program ends
 */
#include "usbtest.h"

#include "test_device.h"

#define LONG_EPS 9
#define STRINGS 5
#define APP_REPLY 200
#define APP_REPLIES 20
#define IDLE_MS 60000

static struct {
    usb_configuration_descriptor_t configuration;
    usb_interface_descriptor_t interface;
    usb_endpoint_descriptor_t endpoints[LONG_EPS];
} long_configuration;

static const uint8_t string_lengths[STRINGS - 1] = { 64, 66, 128, 254 };
static uint16_t string_data[STRINGS - 1][127];

static const usb_configuration_descriptor_t *const desc_configurations[] = {
    &configuration1.configuration, &long_configuration.configuration,
};
static const usb_string_descriptor_t *desc_strings[STRINGS];
static const usb_standard_descriptors_t desc_standard = {
    .device = &device_descriptor,
    .configurations = desc_configurations,
    .langids = &langids,
    .numStrings = STRINGS,
    .strings = desc_strings,
};

static void build_descriptors(void) {
    long_configuration.configuration = configuration1.configuration;
    long_configuration.configuration.bConfigurationValue = 2;
    long_configuration.configuration.wTotalLength = sizeof(long_configuration);
    long_configuration.interface = configuration1.interface;
    long_configuration.interface.bNumEndpoints = LONG_EPS;
    for (uint8_t i = 0; i < LONG_EPS; i++) {
        usb_endpoint_descriptor_t *d = &long_configuration.endpoints[i];
        *d = configuration1.endpoints[0];
        /* 01 81 02 82 ... 05 */
        d->bEndpointAddress = (i / 2 + 1) | (i & 1 ? USB_DEVICE_TO_HOST : USB_HOST_TO_DEVICE);
    }
    desc_strings[0] = &product;
    for (uint8_t i = 0; i < STRINGS - 1; i++) {
        string_data[i][0] = string_lengths[i] | USB_STRING_DESCRIPTOR << 8;
        for (uint8_t c = 1; c < string_lengths[i] / 2; c++) {
            string_data[i][c] = 'A' + (i + c) % 26;
        }
        desc_strings[i + 1] = (const usb_string_descriptor_t *)string_data[i];
    }
    device_descriptor.bNumConfigurations = 2;
}

static volatile bool finish;
static volatile uint8_t app_replies, app_status = 0xFF;
static volatile size_t app_length;
static uint8_t app_reply[APP_REPLY];
static uint8_t end_reply[2] = { 'O', 'K' };
static uint32_t last_request;

static usb_error_t app_sent(usb_endpoint_t endpoint, usb_transfer_status_t status,
                            size_t transferred, usb_transfer_data_t *data) {
    (void)endpoint; (void)data;
    app_status = status;
    app_length = transferred;
    app_replies++;
    return USB_SUCCESS;
}

/* What the control endpoint's registers do around one packet (B30). */
#define REG8(address) (*(volatile uint8_t *)(address))
#define REG24(address) (*(volatile unsigned *)(address))
#define TIMER2 REG24(0xF20010)
#define PROBES 16
static struct { unsigned time; uint8_t cx_isr, cx_fifo, bytes, dma_done; } probes[PROBES];
static uint8_t probe_count, probe_before;

static void probe_packet(void) {
    unsigned start;
    bool cleared = false;
    probe_before = REG8(0xE20144);
    REG8(0xE201C0) = 0x10;              /* DMA to the CX FIFO */
    REG24(0xE201CC) = (unsigned)app_reply;
    REG24(0xE201C9) = 64;
    REG8(0xE201C8) = 0x02;              /* memory to FIFO */
    start = TIMER2;
    REG8(0xE201C8) = 0x03;              /* start */
    while (TIMER2 - start < 48000) {
        uint8_t isr = REG8(0xE20144), fifo = REG8(0xE20120), bytes = REG8(0xE20123);
        uint8_t done = REG8(0xE2014C) & 0x80;
        const uint8_t last = probe_count - 1;
        if (probe_count < PROBES &&
            (!probe_count || probes[last].cx_isr != isr || probes[last].cx_fifo != fifo ||
             probes[last].bytes != bytes || probes[last].dma_done != done)) {
            probes[probe_count].time = TIMER2 - start;
            probes[probe_count].cx_isr = isr;
            probes[probe_count].cx_fifo = fifo;
            probes[probe_count].bytes = bytes;
            probes[probe_count].dma_done = done;
            probe_count++;
        }
        if (done && (isr & 2) && !cleared) {
            REG8(0xE20144) = 2;         /* does control IN come back? */
            cleared = true;
        }
    }
    REG8(0xE2014C) = 0x80;
    REG8(0xE201C0) = 0;
    REG8(0xE20120) = 1;                 /* FIN */
}

static usb_error_t handler(usb_event_t event, void *event_data, usb_callback_data_t *data) {
    (void)data;
    USBTEST_EVENT(event);
    if (event == USB_DEFAULT_SETUP_EVENT) {
        const usb_control_setup_t *setup = event_data;
        last_request = usb_GetCycleCounter();
        if (setup->bmRequestType == (USB_DEVICE_TO_HOST | USB_VENDOR_REQUEST)) {
            usb_device_t host = usb_FindDevice(NULL, NULL, USB_SKIP_HUBS);
            if (setup->bRequest == 0x04 && setup->wLength == sizeof(app_reply)) {
                usb_ScheduleDefaultControlTransfer(host, setup, app_reply, app_sent, NULL);
                return USB_IGNORE;
            }
            if (setup->bRequest == 0x06 && !probe_count) {
                probe_packet();
                return USB_IGNORE;
            }
            if (setup->bRequest == 0x05 && setup->wLength == sizeof(end_reply)) {
                usb_ScheduleDefaultControlTransfer(host, setup, end_reply, NULL, NULL);
                finish = true;
                return USB_IGNORE;
            }
        }
    }
    return USB_SUCCESS;
}

int main(void) {
    usb_error_t error;
    build_descriptors();
    for (uint8_t i = 0; i < sizeof(app_reply); i++) {
        app_reply[i] = i;
    }
    error = usb_Init(handler, NULL, &desc_standard, USB_DEFAULT_INIT_FLAGS);
    CHECK("desc.init", error == USB_SUCCESS, "usb_Init -> %d", error);
    REQUEST("plug");
    last_request = usb_GetCycleCounter();
    while (!finish && usbtest_ms_since(last_request) < IDLE_MS) {
        usb_HandleEvents();
    }
    usbtest_pump(100);
    NOTE("probe: cx isr %02X before", probe_before);
    for (uint8_t i = 0; i < probe_count; i++) {
        NOTE("probe: %u cycles: cx isr %02X fifo %02X bytes %u dma %02X", probes[i].time,
             probes[i].cx_isr, probes[i].cx_fifo, probes[i].bytes, probes[i].dma_done);
    }
    CHECK("desc.host_finished", finish, "no end request from the host");
    CHECK("desc.app_reply_completed",
          app_replies == APP_REPLIES && app_status == USB_TRANSFER_COMPLETED && app_length == APP_REPLY,
          "%u callbacks, status %02X, %u bytes", app_replies, app_status, (unsigned)app_length);
    usb_Cleanup();
    DONE();
    return 0;
}

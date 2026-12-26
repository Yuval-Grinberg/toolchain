/*
 * T-epnum: endpoint numbers above 4 in the calculator's own descriptors (B27).
 * The library does not support them and does not reject them; these tests
 * confirm what the documentation says happens instead ("Device role endpoint
 * numbers" in docs/libraries/usbdrvce.rst).  A PASS means "as documented",
 * not "works".
 *
 * Every case is one configuration of one device, so a person plugs in once and
 * the host (_epnum_script in scenarios.py, which mirrors the table below)
 * selects them with SET_CONFIGURATION.  In each, the program keeps a transfer
 * queued on every endpoint.  Packets carry their endpoint's address in every
 * byte, so one that arrives through another endpoint is noticed.
 *
 *   vendor IN 0xC0/0x03 wValue 0     -> { configuration, transfers queued }
 *   vendor IN 0xC0/0x03 wValue n     -> the same; configuration n comes next
 *   vendor IN 0xC0/0x03 wValue 0xFF  -> the same, and the program ends
 *
 * The announcement lets the test run on libraries without the B29 fix, which
 * only find the first configuration in the list: the program puts the next
 * one there.  (The
 * host read the descriptors when it enumerated, in their proper order.)
 *
 * Param high=1 (scenario epnum-high) runs the cases with endpoints 9 to 15,
 * which overwrite the controller's FIFO registers.
 */
#include "usbtest.h"

#include <string.h>

#include "test_device.h"

#define OUT(n) (USB_HOST_TO_DEVICE | (n))
#define IN(n)  (USB_DEVICE_TO_HOST | (n))
#define BULK USB_BULK_TRANSFER
#define INTR USB_INTERRUPT_TRANSFER
#define MAX_EPS 9
#define IDLE_MS 60000
/* Per endpoint and case.  The host uses two; without a limit the IN endpoints
 * flood CEmu's bus, whose host takes every packet at once. */
#define MAX_TRANSFERS 4

/* What the library's side of a transfer should do. */
enum { DEAD, WORKS, UNKNOWN };  /* UNKNOWN: only noted */

struct ep { uint8_t address, type, mps, expect; };
struct test_case { const char *name; uint8_t n; struct ep eps[MAX_EPS]; };

/* Configuration value = index + 1.  The first is the control: supported
 * numbers only.  The host returns to it after each case. */
static const struct test_case low_cases[] = {
    { "base", 3, { { IN(1), BULK, 64, WORKS }, { OUT(2), BULK, 64, WORKS }, { IN(3), INTR, 8, WORKS } } },
    /* More than two endpoints: no FIFO for 5 to 8. */
    { "ep5_ep6", 4, { { IN(1), BULK, 64, WORKS }, { OUT(2), BULK, 64, WORKS },
                      { IN(5), BULK, 64, DEAD }, { OUT(6), BULK, 64, DEAD } } },
    { "ep7_ep8", 4, { { IN(3), BULK, 64, WORKS }, { OUT(4), BULK, 64, WORKS },
                      { IN(7), BULK, 64, DEAD }, { OUT(8), BULK, 64, DEAD } } },
    /* Reads of IN 7 take endpoint 4's packets (seen by the host). */
    { "in4_in7", 3, { { IN(4), BULK, 64, WORKS }, { OUT(2), BULK, 64, WORKS }, { IN(7), BULK, 64, DEAD } } },
    /* Endpoint 5 sets the type of endpoint 1's FIFO, unless 1 comes later. */
    { "type_after", 3, { { IN(1), INTR, 64, WORKS }, { OUT(2), BULK, 64, WORKS }, { IN(5), BULK, 64, DEAD } } },
    { "type_before", 3, { { IN(5), BULK, 64, DEAD }, { OUT(2), BULK, 64, WORKS }, { IN(1), INTR, 64, WORKS } } },
    /* Two endpoints: FIFOs go by descriptor order.  7 and 8 first: the library
     * leaves the endpoint maps of 5 to 8 behind, and CEmu takes a FIFO's
     * endpoint from the lowest number that maps to it. */
    { "two_7_8", 2, { { OUT(8), BULK, 64, WORKS }, { IN(7), BULK, 64, WORKS } } },
    { "two_5_6", 2, { { OUT(6), BULK, 64, WORKS }, { IN(5), BULK, 64, WORKS } } },
};
static const struct test_case high_cases[] = {
    { "base", 3, { { IN(1), BULK, 64, WORKS }, { OUT(2), BULK, 64, WORKS }, { IN(3), INTR, 8, WORKS } } },
    { "in9", 3, { { OUT(1), BULK, 64, WORKS }, { IN(2), BULK, 64, WORKS }, { IN(9), BULK, 8, DEAD } } },
    { "out11", 3, { { IN(1), BULK, 64, DEAD }, { OUT(2), BULK, 64, DEAD }, { OUT(11), BULK, 64, DEAD } } },
    /* IN 9 has a FIFO here: its transfers complete, but the host gets nothing. */
    { "two_in9", 2, { { OUT(1), BULK, 64, DEAD }, { IN(9), BULK, 8, WORKS } } },
    /* At most 6 endpoints, so that the configuration descriptor fits in one
     * 64-byte packet: libraries without the B30 fix cut longer ones off. */
    { "in9_to_12", 6, { { OUT(1), BULK, 64, UNKNOWN }, { IN(2), BULK, 64, UNKNOWN },
                        { IN(9), BULK, 8, DEAD }, { IN(10), BULK, 8, DEAD }, { IN(11), BULK, 8, DEAD },
                        { IN(12), BULK, 8, DEAD } } },
    { "in13_to_15", 5, { { OUT(1), BULK, 64, UNKNOWN }, { IN(2), BULK, 64, UNKNOWN },
                         { IN(13), BULK, 8, DEAD }, { IN(14), BULK, 8, DEAD }, { IN(15), BULK, 8, DEAD } } },
    { "out9_to_12", 6, { { IN(1), BULK, 64, DEAD }, { OUT(2), BULK, 64, DEAD },
                         { OUT(9), BULK, 64, DEAD }, { OUT(10), BULK, 64, DEAD }, { OUT(11), BULK, 64, DEAD },
                         { OUT(12), BULK, 64, DEAD } } },
    { "out13_to_15", 5, { { IN(1), BULK, 64, UNKNOWN }, { OUT(2), BULK, 64, UNKNOWN },
                          { OUT(13), BULK, 64, DEAD }, { OUT(14), BULK, 64, DEAD }, { OUT(15), BULK, 64, DEAD } } },
};
#define MAX_CASES 8

static const struct test_case *cases;
static uint8_t case_count;

static struct {
    usb_configuration_descriptor_t configuration;
    usb_interface_descriptor_t interface;
    usb_endpoint_descriptor_t endpoints[MAX_EPS];
} descriptors[MAX_CASES];
static const usb_configuration_descriptor_t *case_configurations[MAX_CASES];
static const usb_standard_descriptors_t case_standard = {
    .device = &device_descriptor,
    .configurations = case_configurations,
    .langids = &langids,
    .numStrings = 1,
    .strings = strings,
};

static void build_descriptors(void) {
    for (uint8_t i = 0; i < case_count; i++) {
        const struct test_case *c = &cases[i];
        descriptors[i].configuration = configuration1.configuration;
        descriptors[i].configuration.bConfigurationValue = i + 1;
        descriptors[i].configuration.wTotalLength = sizeof(usb_configuration_descriptor_t) +
            sizeof(usb_interface_descriptor_t) + c->n * sizeof(usb_endpoint_descriptor_t);
        descriptors[i].interface = configuration1.interface;
        descriptors[i].interface.bNumEndpoints = c->n;
        for (uint8_t e = 0; e < c->n; e++) {
            usb_endpoint_descriptor_t *d = &descriptors[i].endpoints[e];
            d->bLength = sizeof(*d);
            d->bDescriptorType = USB_ENDPOINT_DESCRIPTOR;
            d->bEndpointAddress = c->eps[e].address;
            d->bmAttributes = c->eps[e].type;
            d->wMaxPacketSize = c->eps[e].mps;
            d->bInterval = c->eps[e].type == INTR ? 10 : 0;
        }
        case_configurations[i] = &descriptors[i].configuration;
    }
    device_descriptor.bNumConfigurations = case_count;
}

/* The controller's registers 0xE20160-0xE201BF right after the library set up
 * the configuration: IN and OUT endpoints 1-8 (4 bytes each), endpoint maps,
 * FIFO maps, FIFO configuration, FIFO control/status. */
static uint8_t latest_regs[0x60], regs[0x60];  /* regs: the current case's */
#define REG(address) regs[(address) - 0x160]
#define EP_MPS(address) ((REG(address) | REG((address) + 1) << 8) & 0x7FF)

static volatile uint8_t selected;   /* configuration of the last event */
static volatile bool new_selection, finish;
static uint32_t last_request;
static uint8_t status_reply[2];

static usb_error_t handler(usb_event_t event, void *event_data, usb_callback_data_t *data) {
    (void)data;
    USBTEST_EVENT(event);
    if (event == USB_DEFAULT_SETUP_EVENT) {
        const usb_control_setup_t *setup = event_data;
        if (setup->bmRequestType == (USB_DEVICE_TO_HOST | USB_VENDOR_REQUEST) &&
            setup->bRequest == 0x03 && setup->wLength == sizeof(status_reply)) {
            if (setup->wValue == 0xFF) {
                finish = true;
            } else if (setup->wValue && setup->wValue <= case_count) {
                case_configurations[0] = &descriptors[setup->wValue - 1].configuration;
            }
            last_request = usb_GetCycleCounter();
            usb_ScheduleDefaultControlTransfer(usb_FindDevice(NULL, NULL, USB_SKIP_HUBS), setup,
                                               status_reply, NULL, NULL);
            return USB_IGNORE;
        }
    } else if (event == USB_HOST_CONFIGURE_EVENT) {
        const volatile uint8_t *r = (const volatile uint8_t *)0xE20160;
        for (uint8_t i = 0; i < sizeof(latest_regs); i++) {
            latest_regs[i] = r[i];
        }
        selected = ((const usb_configuration_descriptor_t *)event_data)->bConfigurationValue;
        new_selection = true;
        status_reply[1] = 0;
        last_request = usb_GetCycleCounter();
    }
    return USB_SUCCESS;
}

/* One queued transfer per endpoint of the current case. */
static struct slot {
    usb_endpoint_t endpoint;
    uint8_t address, mps;
    volatile bool idle;
    uint8_t completed, cancelled, failed, foreign;
    uint8_t last_foreign, last_failure, last_length;
    uint8_t buffer[64];
} slots[MAX_EPS];

static usb_error_t transfer_done(usb_endpoint_t endpoint, usb_transfer_status_t status,
                                 size_t transferred, usb_transfer_data_t *data) {
    struct slot *s = data;
    (void)endpoint;
    if (status == USB_TRANSFER_COMPLETED) {
        s->completed++;
        s->last_length = transferred;
        if (!(s->address & USB_DEVICE_TO_HOST) && transferred && s->buffer[0] != s->address) {
            s->foreign++;
            s->last_foreign = s->buffer[0];
        }
        s->idle = true;
    } else if (status & USB_TRANSFER_CANCELLED) {
        s->cancelled++;  /* the host selected another configuration */
    } else {
        s->failed++;
        s->last_failure = status;
        s->idle = true;
    }
    return USB_SUCCESS;
}

static const struct test_case *current;
static bool accepted;
static uint8_t seen_cases;  /* bit per case: checked once (base comes back) */

static usb_error_t queue(struct slot *s) {
    s->idle = false;
    if (s->address & USB_DEVICE_TO_HOST) {
        memset(s->buffer, s->address, s->mps);
    }
    return usb_ScheduleTransfer(s->endpoint, s->buffer, s->mps, transfer_done, s);
}

static void start_case(void) {
    usb_device_t host = usb_FindDevice(NULL, NULL, USB_SKIP_HUBS);
    current = &cases[selected - 1];
    memcpy(regs, latest_regs, sizeof(regs));
    accepted = true;
    NOTE("case %s", current->name);
#ifdef USBTEST_HW
    usbtest_flush();  /* on the screen, should the case hang the calculator */
#endif
    memset(slots, 0, sizeof(slots));
    for (uint8_t i = 0; i < current->n; i++) {
        struct slot *s = &slots[i];
        usb_error_t error = USB_ERROR_FAILED;
        s->address = current->eps[i].address;
        s->mps = current->eps[i].mps;
        s->endpoint = usb_GetDeviceEndpoint(host, s->address);
        if (s->endpoint) {
            error = queue(s);
        }
        if (error != USB_SUCCESS) {
            NOTE("%s: endpoint %02X: handle %p, schedule -> %d", current->name, s->address,
                 (void *)s->endpoint, error);
            accepted = false;
        }
    }
    status_reply[0] = selected;
    status_reply[1] = 1;
}

/* The registers the documentation says are, or are not, damaged. */
static bool registers_as_documented(const char *name) {
    if (!strcmp(name, "base") || !strcmp(name, "ep5_ep6")) {
        return (REG(0x1A8) & 15) == 1 && (REG(0x1A9) & 15) == 2 &&
               REG(0x1AC) == 0x22 && REG(0x1AD) == 0x22;
    }
    if (!strcmp(name, "ep7_ep8")) {
        return (REG(0x1AA) & 15) == 3 && (REG(0x1AB) & 15) == 4 &&
               REG(0x1AE) == 0x22 && REG(0x1AF) == 0x22;
    }
    if (!strcmp(name, "in4_in7")) {
        /* The controller's reset value: 5 to 8 use FIFO 3, endpoint 4's. */
        return (REG(0x1AB) & 15) == 4 && REG(0x1AF) == 0x22 && REG(0x1A4) == 0x33 &&
               REG(0x1A5) == 0x33 && REG(0x1A6) == 0x33 && REG(0x1A7) == 0x33;
    }
    if (!strcmp(name, "type_after")) {
        return REG(0x1AC) == 0x22;  /* bulk, though endpoint 1 is interrupt */
    }
    if (!strcmp(name, "type_before")) {
        return REG(0x1AC) == 0x23;  /* interrupt: right */
    }
    if (!strcmp(name, "two_5_6")) {
        return (REG(0x1A8) & 15) == 6 && (REG(0x1AA) & 15) == 5;
    }
    if (!strcmp(name, "two_7_8")) {
        return (REG(0x1A8) & 15) == 8 && (REG(0x1AA) & 15) == 7;
    }
    if (!strcmp(name, "in9") || !strcmp(name, "two_in9")) {
        return EP_MPS(0x180) == 8;  /* OUT 1 has 64 in its descriptor */
    }
    if (!strcmp(name, "out11")) {
        return !(REG(0x1A8) & 15) && !(REG(0x1A9) & 15);  /* FIFOs 0, 1: no endpoint */
    }
    if (!strcmp(name, "in9_to_12") || !strcmp(name, "in13_to_15")) {
        uint8_t first = name[2] == '9' ? 1 : 5, last = name[2] == '9' ? 4 : 7;
        for (uint8_t n = first; n <= last; n++) {
            if (EP_MPS(0x17C + 4 * n) != 8) {
                return false;
            }
        }
        return true;
    }
    if (!strcmp(name, "out13_to_15")) {
        return true;  /* FIFO control/status: does not read back; see the csr note */
    }
    /* out9_to_12: endpoint maps 1-2, FIFO maps 0-1, FIFOs 0-1 disabled. */
    return REG(0x1A0) == 64 && !REG(0x1A1) && !(REG(0x1A8) & 15) && !(REG(0x1A9) & 15) &&
           !(REG(0x1AC) & 0x20) && !(REG(0x1AD) & 0x20);
}

static void check(const char *what, bool ok, const char *detail) {
    char id[40];
    snprintf(id, sizeof(id), "epnum.%s_%s", current->name, what);
    CHECK(id, ok, "%s", detail);
}

static void finish_case(void) {
    char detail[100];
    size_t used = 0;
    bool as_expected = true;
    uint8_t foreign = 0, expected_foreign;
    uint8_t bit;
    if (!current) {
        return;
    }
    detail[0] = '\0';
    for (uint8_t i = 0; i < current->n; i++) {
        const struct slot *s = &slots[i];
        uint8_t expect = current->eps[i].expect;
        /* completed/cancelled/failed/bytes of the last completed; cancelled
         * is the queued transfer the new configuration ended. */
        if (used < sizeof(detail)) {
            used += snprintf(detail + used, sizeof(detail) - used, "%02X:%u/%u/%u/%u ", s->address,
                             s->completed, s->cancelled, s->failed, s->last_length);
        }
        if ((expect == DEAD && (s->completed || s->failed)) || (expect == WORKS && !s->completed)) {
            as_expected = false;
        }
        if (s->failed) {
            NOTE("%s: endpoint %02X last failed with status %02X", current->name, s->address,
                 s->last_failure);
        }
        if (s->foreign) {
            /* 00: CEmu's host, answering a receive it did not expect. */
            if (s->last_foreign) {
                foreign = s->last_foreign;
            }
            NOTE("%s: endpoint %02X got %u packets not its own, last from %02X", current->name,
                 s->address, s->foreign, s->last_foreign);
        }
    }
    bit = 1 << (current - cases);
    NOTE("%s: %s", current->name, detail);
    if (seen_cases & bit) {
        return;
    }
    seen_cases |= bit;
    NOTE("%s: out %u %u %u %u %u %u %u %u", current->name, EP_MPS(0x180), EP_MPS(0x184),
         EP_MPS(0x188), EP_MPS(0x18C), EP_MPS(0x190), EP_MPS(0x194), EP_MPS(0x198), EP_MPS(0x19C));
    NOTE("%s: epmap %02X %02X %02X %02X %02X %02X %02X %02X fifo %02X %02X %02X %02X cfg %02X %02X %02X %02X csr %02X %02X %02X %02X",
         current->name, REG(0x1A0), REG(0x1A1), REG(0x1A2), REG(0x1A3), REG(0x1A4), REG(0x1A5),
         REG(0x1A6), REG(0x1A7), REG(0x1A8), REG(0x1A9), REG(0x1AA), REG(0x1AB), REG(0x1AC),
         REG(0x1AD), REG(0x1AE), REG(0x1AF), REG(0x1B1), REG(0x1B5), REG(0x1B9), REG(0x1BD));
    check("accepted", accepted, "see NOTE");
    check("registers", registers_as_documented(current->name), "see NOTE");
    check("transfers", as_expected, detail);
    /* With OUT 4 in use, a packet for OUT 8 arrives there. */
    expected_foreign = !strcmp(current->name, "ep7_ep8") ? OUT(8) : 0;
    check("own_packets", foreign == expected_foreign, "see NOTE");
}

int main(void) {
    usb_error_t error;
    if (usbtest_param("high", 0)) {
        cases = high_cases;
        case_count = sizeof(high_cases) / sizeof(*high_cases);
    } else {
        cases = low_cases;
        case_count = sizeof(low_cases) / sizeof(*low_cases);
    }
    build_descriptors();
    error = usb_Init(handler, NULL, &case_standard, USB_DEFAULT_INIT_FLAGS);
    CHECK("epnum.init", error == USB_SUCCESS, "usb_Init -> %d", error);
    REQUEST("plug");
    last_request = usb_GetCycleCounter();
    while (!finish && usbtest_ms_since(last_request) < IDLE_MS) {
        usb_HandleEvents();
        if (new_selection) {
            new_selection = false;
            if (selected != status_reply[0]) {
                finish_case();
            }
            start_case();
        }
        for (uint8_t i = 0; current && !new_selection && i < current->n; i++) {
            if (slots[i].idle && slots[i].completed + slots[i].failed < MAX_TRANSFERS) {
                queue(&slots[i]);
            }
        }
    }
    finish_case();
    CHECK("epnum.all_cases_ran", finish && seen_cases == (1 << case_count) - 1,
          "finish %d, cases %02X", finish, seen_cases);
    usbtest_pump(100);
    usb_Cleanup();
    DONE();
    return 0;
}

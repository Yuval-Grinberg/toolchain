/*
 * T-down (srldrvce): the USB serial library in both roles.
 *   mode 0, host role: against the CDC-ACM model (harness/cemu_usb_peer/cdc.py),
 *          which loops bulk data back. srl_Open at 115200 baud, echo a short
 *          and a long message, then unplug.
 *   mode 1, device role: srldrvce's own CDC descriptors, driven by the
 *          scripted host, which sets the line coding and sends a message
 *          that this program echoes back.
 *   mode 2, host role, Phase 3c BW-class: echo 16 KiB through the CDC model
 *          as fast as srl_Write and srl_Read allow, checked byte for byte.
 * srl_Open is called from main: the header says not to call it from an
 * event handler.
 */
#include <srldrvce.h>
#include <string.h>
#include <usbdrvce.h>

#include "usbtest.h"

#define DEVICE_MESSAGE_LENGTH 11  /* scenarios.py _srl_device_script */

static srl_device_t srl;
static uint8_t srl_buffer[512];
static usb_device_t device;
static volatile bool enabled, configured, disconnected;

static usb_error_t handler(usb_event_t event, void *event_data, usb_callback_data_t *data) {
    usb_error_t error = srl_UsbEventCallback(event, event_data, data);
    if (error != USB_SUCCESS) {
        return error;
    }
    if (event == USB_DEVICE_CONNECTED_EVENT && !(usb_GetRole() & USB_ROLE_DEVICE)) {
        usb_ResetDevice(event_data);
    } else if (event == USB_DEVICE_ENABLED_EVENT && !(usb_GetRole() & USB_ROLE_DEVICE)) {
        device = event_data;
        enabled = true;
    } else if (event == USB_HOST_CONFIGURE_EVENT) {
        configured = true;
    } else if (event == USB_DEVICE_DISCONNECTED_EVENT) {
        disconnected = true;
    }
    return USB_SUCCESS;
}

/* Write n bytes and read n bytes back, pumping events; returns bytes matched. */
static size_t echo(const uint8_t *out, uint8_t *in, size_t n, uint32_t timeout_ms) {
    size_t sent = 0, got = 0;
    uint32_t start = usb_GetCycleCounter();
    while (got < n && usbtest_ms_since(start) < timeout_ms) {
        if (sent < n) {
            int w = srl_Write(&srl, out + sent, n - sent);
            if (w < 0) {
                NOTE("srl_Write -> %d", w);
                break;
            }
            sent += (size_t)w;
        }
        int r = srl_Read(&srl, in + got, n - got);
        if (r < 0) {
            NOTE("srl_Read -> %d", r);
            break;
        }
        got += (size_t)r;
        usb_HandleEvents();
    }
    size_t i;
    for (i = 0; i < got && in[i] == out[i]; i++) {
    }
    return i;
}

static void host_role(void) {
    static uint8_t out[300], in[300];
    srl_error_t error;
    size_t matched;
    int r;

    REQUEST("plug");
    usbtest_wait(&enabled, 3000);
    error = enabled ? srl_Open(&srl, device, srl_buffer, sizeof(srl_buffer), SRL_INTERFACE_ANY,
                               115200)
                    : SRL_ERROR_INVALID_DEVICE;
    CHECK("srl.host_open", error == SRL_SUCCESS, "-> %d", error);
    if (error != SRL_SUCCESS) {
        return;
    }
    CHECK("srl.host_type_cdc", srl.type == SRL_TYPE_CDC, "type %u", srl.type);

    matched = echo((const uint8_t *)"hello serial", in, 12, 2000);
    CHECK("srl.host_echo_short", matched == 12, "%u of 12 bytes", (unsigned)matched);
    for (size_t i = 0; i < sizeof(out); i++) {
        out[i] = (uint8_t)(i * 13 + 7);
    }
    matched = echo(out, in, sizeof(out), 3000);
    CHECK("srl.host_echo_300", matched == sizeof(out), "%u of %u bytes", (unsigned)matched,
          (unsigned)sizeof(out));

    /* Unplug: keep pumping events even if usb_HandleEvents reports an error,
     * so S2 (the error) and S1 (srl_Read's result) show up separately.
     * REQUEST_BUSY: in the hardware mode the prompt must not handle the
     * unplug, or this loop would not see the error. */
    REQUEST_BUSY("unplug");
    {
        usb_error_t first_error = USB_SUCCESS;
        uint32_t start = usb_GetCycleCounter();
        while (!disconnected && usbtest_ms_since(start) < 2000) {
            usb_error_t e = usb_HandleEvents();
            if (e != USB_SUCCESS && first_error == USB_SUCCESS) {
                first_error = e;
            }
        }
        CHECK("srl.host_disconnected_event", disconnected, "no DISCONNECTED event");
        CHECK("srl.host_handle_events_after_unplug", first_error == USB_SUCCESS,
              "usb_HandleEvents -> %d", first_error);
    }
    r = srl_Read(&srl, in, 1);
    CHECK("srl.host_read_after_unplug", r == SRL_ERROR_DEVICE_DISCONNECTED,
          "srl_Read -> %d", r);
    r = srl_Write(&srl, out, 1);
    CHECK("srl.host_write_after_unplug", r == SRL_ERROR_DEVICE_DISCONNECTED,
          "srl_Write -> %d", r);
    srl_Close(&srl);
}

static void device_role(void) {
    static uint8_t in[DEVICE_MESSAGE_LENGTH];
    srl_error_t error;
    size_t got = 0;
    uint32_t start;

    REQUEST("plug");
    usbtest_wait(&configured, 5000);
    CHECK("srl.device_configured", configured, "no HOST_CONFIGURE event");
    if (!configured) {
        return;
    }
    error = srl_Open(&srl, usb_FindDevice(NULL, NULL, USB_SKIP_HUBS), srl_buffer,
                     sizeof(srl_buffer), SRL_INTERFACE_ANY, 9600);
    CHECK("srl.device_open", error == SRL_SUCCESS, "-> %d", error);
    if (error != SRL_SUCCESS) {
        return;
    }
    start = usb_GetCycleCounter();
    while (got < sizeof(in) && usbtest_ms_since(start) < 3000) {
        int r = srl_Read(&srl, in + got, sizeof(in) - got);
        if (r < 0) {
            break;
        }
        got += (size_t)r;
        usb_HandleEvents();
    }
    CHECK("srl.device_read", got == sizeof(in) && !memcmp(in, "ping serial", sizeof(in)),
          "%u bytes", (unsigned)got);
    CHECK("srl.device_write", srl_Write(&srl, in, got) == (int)got, "short write");
    usbtest_pump(500);  /* let the host collect the echo */
    srl_Close(&srl);
}

/* BW-class: SRL_BW bytes of the pattern i*13+7 out and back, streaming. */
#define SRL_BW 16384

static void host_bw(void) {
    static uint8_t pattern[256], in[256];
    size_t sent = 0, got = 0, bad = SRL_BW;
    srl_error_t error;

    REQUEST("plug");
    usbtest_wait(&enabled, 3000);
    error = enabled ? srl_Open(&srl, device, srl_buffer, sizeof(srl_buffer), SRL_INTERFACE_ANY,
                               115200)
                    : SRL_ERROR_INVALID_DEVICE;
    CHECK("srlbw.open", error == SRL_SUCCESS, "-> %d", error);
    if (error != SRL_SUCCESS) {
        return;
    }
    usbtest_stopwatch_start();
    for (unsigned i = 0; i < sizeof(pattern); i++) {
        pattern[i] = (uint8_t)(i * 13 + 7);
    }
    uint32_t start = usbtest_now();
    while (got < SRL_BW && usbtest_now() - start < 20UL * 48000000) {
        if (sent < SRL_BW) {
            size_t off = sent % sizeof(pattern), n = sizeof(pattern) - off;
            if (n > SRL_BW - sent) {
                n = SRL_BW - sent;
            }
            int w = srl_Write(&srl, pattern + off, n);
            if (w < 0) {
                NOTE("srl_Write -> %d", w);
                break;
            }
            sent += (size_t)w;
        }
        int r = srl_Read(&srl, in, sizeof(in));
        if (r < 0) {
            NOTE("srl_Read -> %d", r);
            break;
        }
        for (int i = 0; i < r; i++, got++) {
            if (in[i] != pattern[got % sizeof(pattern)] && bad == SRL_BW) {
                bad = got;
            }
        }
        usb_HandleEvents();
    }
    uint32_t c = usbtest_now() - start;
    CHECK("srlbw.echo_16384_intact", got == SRL_BW && bad == SRL_BW,
          "%u of %u back, first bad %u", (unsigned)got, SRL_BW, (unsigned)bad);
    METRIC_TOL("srlbw/echo_16384_Bps", (uint32_t)((uint64_t)SRL_BW * 48000000 / (c ? c : 1)),
               "B/s", "0.1");
    REQUEST("unplug");
    usbtest_wait(&disconnected, 1000);
}

int main(void) {
    unsigned mode;
    usb_error_t error;

    NOTE("start");
    mode = usbtest_param("mode", 0);
    error = usb_Init(handler, NULL, srl_GetCDCStandardDescriptors(), USB_DEFAULT_INIT_FLAGS);
    CHECK("srl.init", error == USB_SUCCESS, "usb_Init -> %d", error);
    if (mode == 0) {
        host_role();
    } else if (mode == 2) {
        host_bw();
    } else {
        device_role();
    }
    usb_Cleanup();
    DONE();
    return 0;
}

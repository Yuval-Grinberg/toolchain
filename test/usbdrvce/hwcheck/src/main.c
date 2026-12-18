/*
 * hwcheck: facts about the calculator that the library relies on, read from
 * user code, for Phase 7 (each OS version) and as a check in CEmu.
 *
 * F9/B7: the OS jump-table entries the library calls to power VBUS,
 * ti.usb_EnableVbusSupply (0x021B70) and ti.usb_DisableVbusSupply
 * (0x021C68), were read from OS 5.3.0. Each is a jp to a wrapper that calls
 * two boot routines: 0x3C0 then 0x3C8, and 0x3C4 then 0x3BC. This checks
 * that the running OS still does so; each NOTE gives the bytes read.
 */
#include "usbtest.h"

#include <string.h>

static const uint8_t *target(uint24_t entry) {
    const uint8_t *p = (const uint8_t *)entry;
    return p[0] == 0xC3 ? (const uint8_t *)(p[1] | p[2] << 8 | (uint24_t)p[3] << 16) : NULL;
}

/* True when `code` calls `first` and later `second` within its first 24 bytes. */
static bool calls(const uint8_t *code, uint24_t first, uint24_t second) {
    int found = 0;
    if (!code) {
        return false;
    }
    for (int i = 0; i + 4 <= 24 && found < 2; i++) {
        uint24_t want = found ? second : first;
        if (code[i] == 0xCD && (code[i + 1] | code[i + 2] << 8 | (uint24_t)code[i + 3] << 16) == want) {
            found++;
            i += 3;
        }
    }
    return found == 2;
}

static void check(const char *id, uint24_t entry, uint24_t first, uint24_t second) {
    const uint8_t *code = target(entry);
    const uint8_t *e = (const uint8_t *)entry;
    NOTE("%s: %06X: %02X %02X %02X %02X -> %06X", id, (unsigned)entry, e[0], e[1], e[2], e[3],
         (unsigned)code);
    if (code) {
        NOTE("%s: %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X", id, code[0],
             code[1], code[2], code[3], code[4], code[5], code[6], code[7], code[8], code[9],
             code[10], code[11]);
    }
    CHECK(id, calls(code, first, second), "the wrapper does not call %06X then %06X",
          (unsigned)first, (unsigned)second);
}

int main(void) {
    NOTE("start");
    check("hwcheck.enable_vbus_supply", 0x021B70, 0x0003C0, 0x0003C8);
    check("hwcheck.disable_vbus_supply", 0x021C68, 0x0003C4, 0x0003BC);
    {
        const uint8_t *boot = (const uint8_t *)0x0003BC;
        bool jumps = boot[0] == 0xC3 && boot[4] == 0xC3 && boot[8] == 0xC3 && boot[12] == 0xC3;
        CHECK("hwcheck.boot_entries_are_jumps", jumps, "boot 0003BC-0003C8 are not four jp");
    }
    DONE();
    return 0;
}

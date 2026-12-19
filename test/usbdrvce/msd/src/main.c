/*
 * T-down (msddrvce): the mass-storage library against the MSD peer model
 * (harness/cemu_usb_peer/msd.py) on an image the scenario builds:
 *   8192 blocks of 512 bytes; byte i of block b is (b * 31 + i) & 0xFF,
 *   except block 0, an MBR with two primary partitions:
 *     type 0x0C at 2048, 4096 blocks; type 0x83 at 6144, 2048 blocks.
 * Audit items M1 (last_lba top byte) and M2 (msd_Info block count).
 *
 * Param "bw" 1 is Phase 3c BW-class instead: sequential reads of 1 MiB
 * (blocks 2048-4095) one block a call and eight blocks (4 KiB) a call, every
 * block checked; then writes of eight blocks a call (1 MiB at 4096) and one
 * block a call (256 KiB at 6144), with a pattern of their own, read back and
 * checked. Rates in B/s, and the cycles each call costs above the bus time.
 */
#include <msddrvce.h>
#include <string.h>
#include <usbdrvce.h>

#include "usbtest.h"

#define BLOCKS 8192

static usb_device_t device;
static volatile bool enabled, async_done;
static volatile msd_error_t async_error;
static msd_t msd;
static uint8_t buffer[8 * MSD_BLOCK_SIZE];

static usb_error_t handler(usb_event_t event, void *event_data, usb_callback_data_t *data) {
    (void)data;
    if (event == USB_DEVICE_CONNECTED_EVENT && !(usb_GetRole() & USB_ROLE_DEVICE)) {
        usb_ResetDevice(event_data);
    } else if (event == USB_DEVICE_ENABLED_EVENT) {
        device = event_data;
        enabled = true;
    }
    return USB_SUCCESS;
}

static void async_callback(msd_error_t error, struct msd_transfer *xfer) {
    (void)xfer;
    async_error = error;
    async_done = true;
}

/* First offset in n bytes at block lba that differs from the pattern, or n. */
static size_t check_pattern(const uint8_t *p, uint32_t lba, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (p[i] != (uint8_t)(lba * 31 + i % MSD_BLOCK_SIZE)) {
            return i;
        }
        if (i % MSD_BLOCK_SIZE == MSD_BLOCK_SIZE - 1) {
            lba++;
        }
    }
    return n;
}

/* ---- BW-class ---- */
static void wpattern(uint8_t *p, uint32_t lba, unsigned blocks) {
    for (unsigned b = 0; b < blocks; b++, lba++) {
        for (unsigned i = 0; i < MSD_BLOCK_SIZE; i++) {
            *p++ = (uint8_t)(lba * 7 + i + 0x5A);
        }
    }
}

static bool wpattern_ok(const uint8_t *p, uint32_t lba, unsigned blocks) {
    for (unsigned b = 0; b < blocks; b++, lba++) {
        for (unsigned i = 0; i < MSD_BLOCK_SIZE; i++) {
            if (*p++ != (uint8_t)(lba * 7 + i + 0x5A)) {
                return false;
            }
        }
    }
    return true;
}

static uint32_t rate(uint32_t bytes, uint32_t cycles) {
    return (uint32_t)((uint64_t)bytes * 48000000 / (cycles ? cycles : 1));
}

/* Reads `total` blocks from lba, `per` a call; returns cycles, or 0 when a
 * read failed or a block was wrong (checking is not timed). */
static uint32_t read_run(uint32_t lba, unsigned total, unsigned per, bool written) {
    uint32_t cycles = 0;
    for (unsigned done = 0; done < total; done += per) {
        uint32_t t0 = usbtest_now();
        uint24_t got = msd_Read(&msd, lba + done, per, buffer);
        cycles += usbtest_now() - t0 - usbtest_read_cost;
        bool ok = got == per && (written ? wpattern_ok(buffer, lba + done, per)
                                         : check_pattern(buffer, lba + done,
                                                         per * MSD_BLOCK_SIZE) ==
                                               per * MSD_BLOCK_SIZE);
        if (!ok) {
            NOTE("read at %lu: %u of %u blocks", (unsigned long)(lba + done), (unsigned)got, per);
            return 0;
        }
    }
    return cycles;
}

static uint32_t write_run(uint32_t lba, unsigned total, unsigned per) {
    uint32_t cycles = 0;
    for (unsigned done = 0; done < total; done += per) {
        wpattern(buffer, lba + done, per);
        uint32_t t0 = usbtest_now();
        uint24_t put = msd_Write(&msd, lba + done, per, buffer);
        cycles += usbtest_now() - t0 - usbtest_read_cost;
        if (put != per) {
            NOTE("write at %lu: %u of %u blocks", (unsigned long)(lba + done), (unsigned)put, per);
            return 0;
        }
    }
    return cycles;
}

static void bw_class(void) {
    static const struct { const char *name; uint32_t lba; unsigned total, per; bool write; } runs[] = {
        { "read_by_1", 2048, 2048, 1, false },
        { "read_by_8", 2048, 2048, 8, false },
        { "write_by_8", 4096, 2048, 8, true },
        { "write_by_1", 6144, 512, 1, true },
    };
    usbtest_stopwatch_start();
    char id[48];
    for (unsigned r = 0; r < sizeof(runs) / sizeof(runs[0]); r++) {
        uint32_t c = runs[r].write ? write_run(runs[r].lba, runs[r].total, runs[r].per)
                                   : read_run(runs[r].lba, runs[r].total, runs[r].per, false);
        bool ok = c && (!runs[r].write || read_run(runs[r].lba, runs[r].total, 8, true));
        sprintf(id, "msdbw.%s_intact", runs[r].name);
        CHECK(id, ok, "failed (see NOTE)");
        if (!ok) {
            continue;
        }
        uint32_t bytes = (uint32_t)runs[r].total * MSD_BLOCK_SIZE;
        sprintf(id, "msdbw/%s_Bps", runs[r].name);
        METRIC_TOL(id, rate(bytes, c), "B/s", "0.1");
        sprintf(id, "msdbw/%s_cycles_per_call", runs[r].name);
        METRIC_TOL(id, c / (runs[r].total / runs[r].per), "cycles", "0.1");
    }
}

int main(void) {
    static msd_transfer_t xfer;
    static msd_partition_t parts[4];
    msd_error_t error;
    msd_info_t info;
    uint24_t count;
    uint8_t found;

    NOTE("start");
    usb_Init(handler, NULL, NULL, USB_DEFAULT_INIT_FLAGS);
    REQUEST("plug");
    usbtest_wait(&enabled, 3000);
    error = enabled ? msd_Open(&msd, device) : MSD_ERROR_INVALID_DEVICE;
    CHECK("msd.open", error == MSD_SUCCESS, "-> %d", error);
    if (error != MSD_SUCCESS) {
        usb_Cleanup();
        DONE();
        return 0;
    }

    if (usbtest_param("bw", 0)) {
        bw_class();
        msd_Close(&msd);
        usb_Cleanup();
        DONE();
        return 0;
    }

    /* M3: msd_Open's control requests must not leave a timeout timer
     * running; it would fire about 1 s later inside whatever call runs. */
    {
        uint32_t start = usb_GetCycleCounter();
        usb_error_t events = USB_SUCCESS;
        while (events == USB_SUCCESS && usbtest_ms_since(start) < 1200) {
            events = usb_HandleEvents();
        }
        CHECK("msd.no_stray_timeout", events == USB_SUCCESS,
              "usb_HandleEvents -> %d after %lu ms", events,
              (unsigned long)usbtest_ms_since(start));
    }

    error = msd_Info(&msd, &info);
    CHECK("msd.info_block_size", error == MSD_SUCCESS && info.bsize == MSD_BLOCK_SIZE,
          "-> %d, bsize %lu", error, (unsigned long)info.bsize);
    /* M2: documented as the number of blocks; it is the last LBA. */
    CHECK("msd.info_block_count", info.bnum == BLOCKS, "bnum %lu", (unsigned long)info.bnum);

    count = msd_Read(&msd, 1, 1, buffer);
    CHECK("msd.read_one", count == 1 && check_pattern(buffer, 1, MSD_BLOCK_SIZE) == MSD_BLOCK_SIZE,
          "%u blocks, first bad byte %u", (unsigned)count,
          (unsigned)check_pattern(buffer, 1, MSD_BLOCK_SIZE));
    count = msd_Read(&msd, 10, 4, buffer);
    CHECK("msd.read_four", count == 4 && check_pattern(buffer, 10, (4 * MSD_BLOCK_SIZE)) == (4 * MSD_BLOCK_SIZE),
          "%u blocks, first bad byte %u", (unsigned)count,
          (unsigned)check_pattern(buffer, 10, (4 * MSD_BLOCK_SIZE)));
    count = msd_Read(&msd, BLOCKS - 1, 1, buffer);
    CHECK("msd.read_last_block",
          count == 1 && check_pattern(buffer, BLOCKS - 1, MSD_BLOCK_SIZE) == MSD_BLOCK_SIZE,
          "%u blocks", (unsigned)count);

    for (size_t i = 0; i < 2 * MSD_BLOCK_SIZE; i++) {
        buffer[i] = (uint8_t)(0xA5 ^ i ^ (i >> 8));
    }
    count = msd_Write(&msd, 100, 2, buffer);
    memset(buffer, 0, sizeof(buffer));
    if (count == 2) {
        count = msd_Read(&msd, 100, 2, buffer);
    }
    {
        size_t i;
        for (i = 0; i < 2 * MSD_BLOCK_SIZE && buffer[i] == (uint8_t)(0xA5 ^ i ^ (i >> 8)); i++) {
        }
        CHECK("msd.write_read_back", count == 2 && i == 2 * MSD_BLOCK_SIZE,
              "%u blocks, first bad byte %u", (unsigned)count, (unsigned)i);
    }

    memset(&xfer, 0, sizeof(xfer));
    xfer.msd = &msd;
    xfer.lba = 20;
    xfer.buffer = buffer;
    xfer.count = 1;
    xfer.callback = async_callback;
    error = msd_ReadAsync(&xfer);
    if (error == MSD_SUCCESS) {
        usbtest_wait(&async_done, 2000);
    }
    CHECK("msd.read_async", error == MSD_SUCCESS && async_done && async_error == MSD_SUCCESS &&
          check_pattern(buffer, 20, MSD_BLOCK_SIZE) == MSD_BLOCK_SIZE,
          "-> %d, done %d, error %d", error, async_done, async_error);

    found = msd_FindPartitions(&msd, parts, 4);
    CHECK("msd.partition_count", found == 2, "%u partitions", found);
    CHECK("msd.partition_first_lba", found == 2 && parts[0].first_lba == 2048 &&
          parts[1].first_lba == 6144, "%08lX %08lX", (unsigned long)parts[0].first_lba,
          (unsigned long)parts[1].first_lba);
    /* M1: the top byte of last_lba comes from the partition type. */
    CHECK("msd.partition_last_lba", found == 2 && parts[0].last_lba == 6143 &&
          parts[1].last_lba == 8191, "%08lX %08lX", (unsigned long)parts[0].last_lba,
          (unsigned long)parts[1].last_lba);

    msd_Close(&msd);
    usb_Cleanup();
    DONE();
    return 0;
}

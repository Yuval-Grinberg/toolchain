# usbdrvce tests on a real calculator (Phase 7)

The test programs that run in CEmu also run on a calculator. Built with
`-DUSBTEST_HW`, `common/usbtest.h` writes the result lines (`TEST`, `NOTE`,
`METRIC`, `REQ`, `DONE`) to the AppVar **UTLOG** and to the screen instead
of the debug console, and reads parameters from the AppVar **UTPARAM**
(`name=value` lines).
- Lines are kept in RAM and written only at blocking points (a `REQ` prompt,
  `DONE`, a full 4 KB buffer), so slow output does not change the timings.
- A `REQ` (plug, unplug, ...) shows a prompt: do what it says, then press
  [enter].
- The screen shows the last 9 rows of the log (lines wrap at 26 characters)
  and the prompt on the bottom row. It is redrawn at each blocking point,
  because Cesium leaves the OS's auto-scroll flag off, and `os_NewLine` then
  garbles a full screen (`os_SetFlag(APP, AUTOSCROLL)` turns it on).
- The first line records the system: `NOTE hw os=... boot=... hwver=...
  type=...`. The calculator ID is not logged, nor the flash wait states:
  their port reads 0 from a program on hardware.

You start the programs on the calculator yourself, from Cesium (OS 5.5 and
later need arTIfiCE). Send the files with TI Connect CE or tilp, or with
`hw/tilink.c` on Linux (see "Linux only" below).

## Steps

Build the libraries under test (`make libs` at the repository root), then:

    hw/run_hw_tests.py prepare --out BUNDLE --clibs ../../clibs.8xg
    hw/run_hw_tests.py simulate BUNDLE --out CEMU --cemu cemu-headless --rom ROM
    hw/run_hw_tests.py report --out CEMU CEMU/*-UTLOG.8xv

1. `prepare` builds release programs (`bin-hwrel/`) for the H-core
   scenarios, the ones without a USB peer: `init`, `timer`, `timing`,
   `hwcheck` and `example-timer`. Use `-k <scenario>` for others. For each
   scenario it writes a folder with the program and its UTPARAM, and
   `CHECKLIST.md`.
2. `simulate` runs the bundle in CEmu the way a person would. It checks the
   bundle, and it gives the CEmu metrics of the same build
   (`metrics-<os>.json`).
3. On the calculator, follow `CHECKLIST.md`: back up first, send the clibs
   once, then for each scenario send its folder, run the program, and
   receive UTLOG as `<scenario>-UTLOG.8xv`.
4. Report the calculator's logs against the simulation:

       hw/run_hw_tests.py report --out HW --reference CEMU/metrics-<os>.json HW/*-UTLOG.8xv

   The report classifies tests like `run_usb_tests.py`: `xfail` merged with
   the scenario's `hw_xfail`. It writes `hw-report-<os>.md` and
   `metrics-<os>.json`. Compare with a simulation of the same bundle:
   `perf-baseline.json` comes from `-O0` debug builds.

## Checking the harness itself

`run_usb_tests.py --hw-mode` runs a debug build of the hardware mode
(`bin-hw/`) in CEmu. A debug build also mirrors every line to the console,
plus `WAITKEY` when it waits for [enter] and `KEYOK` when it took the key.
The runner answers the prompts, pressing [enter] again every 300 ms until
`KEYOK` (a press is missed while the library is in a blocking enumeration
delay; on the calculator, press again if nothing happens), and adds `<hw>.utlog_matches_console`: UTLOG must hold exactly the console's
lines. `receive-file` in CEmu's headless CLI reads UTLOG back.

## What H-core settles on hardware

- `timer`: Timer 2 match interrupts under the real OS (F4; CEmu delivers
  them as a pulse).
- `timing`: the stopwatch and the counter on real silicon.
- `hwcheck`: the OS jump-table entries the library calls to power VBUS (F9)
  on the calculator's OS version.
- `init`: init and cleanup.
- `example-timer`: the shipped example ends by itself.

## H-dev: a PC as the USB host (Linux, or Windows with WSL)

The calculator is the USB device; `hw/pc_host.py` is its host. It runs the
same host scripts as CEmu (`scenarios.py`) through `hw/physical_host.py`,
on pyusb. The kernel enumerates the calculator, so `attach` and
`set_address` do nothing there. Every transfer waits at least 30 s,
because a person presses [enter] between steps. `dev-dma` injects DMA
faults that only CEmu can produce, so it stays CEmu-only.

`prepare` puts the PC side in the bundle's `pc/` folder: it needs Python 3
and pyusb, nothing from the toolchain.

**WSL setup, once.**
- Windows (an administrator terminal): `winget install usbipd`.
- WSL: `sudo apt install python3-usb` (pyusb and libusb). Run `pc_host.py`
  with `sudo`, or add a udev rule for the IDs below.

**Streaming measurements.** `bw-dev-burst`, `bw-dev-4m` (4 MiB each way) and
`frames` (320x240 8 bpp pictures, 60 each way; the screen shows grey test
pictures meanwhile) measure what the calculator sustains: the PC queues each
stream as one transfer, and with the ready handshake (vendor IN 0x13) it
starts only once the calculator has its first transfer queued. The `-work`
variants run app work between `usb_HandleEvents` calls and report the CPU
share an app keeps (`*_headroom_permille`).
`bw-dev-tight` is `bw-dev` with a wait loop of nothing but
`usb_HandleEvents()` calls: what a program that only pumps events gets.
Run its PC side as `pc_host.py bw-dev`, and copy `output/bw-dev-host.json`
to `output/bw-dev-tight-host.json` before `run_hw_tests.py report`.
The calculator-side figures of a stream include any wait for [enter]; the
PC's (`*-host.json`) are the bus-side rates.

**Do not replug a calculator that is already connected.** It enumerates as the
test device when the program starts, and the PC begins at once: unplugging it
at `REQ plug` then breaks off the test (`dev.bulk_echo` fails). Only wait and
press [enter].

**Each device-role scenario.**
1. In WSL: `sudo python3 pc/hw/pc_host.py <scenario> --out output`. It
   waits for the first USB device that appears.
2. Start the program on the calculator. At `REQ plug`, plug the calculator
   into the PC.
3. In the administrator terminal, run `usbipd list` and find the calculator
   by its ID:
   - `1234:DE0C`: the test device (`dev`, `dev-halt`, `dev-3ep`, `dev-halt-3ep`, `dev-desc`, `dev-configs`, `epnum`, `epnum-high`, `os-device`, `bw-dev`,
     `bw-dev-burst`, `bw-dev-tight`, `bw-dev-4m`, `bw-dev-4m-work`, `frames`,
     `frames-work`, `hsprobe`);
   - `16C0:05E1`: srldrvce's serial device (`srl-device`);
   - `0451:E008`: TI's own ID.
   The first time each ID appears, run `usbipd bind --busid <busid>`. Then
   run `usbipd attach --wsl --busid <busid>`.
4. Wait until `pc_host` prints `device ...`: WSL has then configured the
   calculator. Then press [enter] on the calculator. Pressing earlier lets
   the program's 5 s wait for the configuration run out.
5. `pc_host` prints the host's results and writes `<scenario>-host.json`.
   Finish the program and receive UTLOG next to it. `report` merges the
   two; a missing JSON shows its tests as MISSING.

Before a TI Connect CE step, run `usbipd detach --busid <busid>`: the
calculator belongs to WSL while it is attached.

Privacy: `pc_host` reads no string descriptor and never prints the pyusb
device object, because srldrvce puts the calculator's ID in its serial
number.

`hw/test_physical_host.py` checks the adapter offline. A fake pyusb device
answers as the library does in CEmu, and each scenario must give CEmu's
verdicts.

### dev-desc: control replies over 64 bytes (B30)

Plug in once; `pc_host.py` does the rest in a few seconds. The kernel reads
the 81-byte configuration descriptor when it enumerates the calculator: with
the bug it logs `config index 1 descriptor too short (expected 81, got 64)`,
and with the fix nothing. Two things only the calculator can show:
- `host.string_64` and `host.string_128`: the controller ends a reply that is
  a multiple of 64 bytes, and shorter than the PC asked for, with a
  zero-length packet (CEmu's host learns the end from FIN alone);
- when the next packet may be loaded. A first fix waited for the CX FIFO's
  empty bit: it passed in CEmu and lost data on the calculator. The `probe`
  notes show the control IN status and the empty bit about 80 us after a
  packet is loaded.

### dev-configs: several configurations (B29)

Plug in once; `pc_host.py` does the rest in a few seconds. It selects each of
the three configurations in changing order and exchanges data on its
endpoints. The two values that do not exist are sent as raw control requests,
because Linux refuses to pass them on through its own call; Linux may log a
warning about that.

### epnum, epnum-high: unsupported endpoint numbers (B27)

These confirm "Device role endpoint numbers" in `docs/libraries/usbdrvce.rst`:
what happens when the calculator's descriptors use endpoints 5 to 15. A PASS
means "as documented", not "works". Plug in once; `pc_host.py` then selects
one configuration per case, tries every endpoint, and returns to a supported
configuration (`base`) after each. Endpoints that must not work take 1 s each.

| Test | If it fails on the calculator |
|---|---|
| `epnum.<case>_accepted` | the library reported an error after all |
| `epnum.<case>_registers` | the controller's registers do not hold what the page says; the `epmap` and `out` notes show them |
| `epnum.<case>_transfers` | an endpoint listed as dead completed a transfer, or one listed as working did not (note: completed/cancelled/failed/last length per endpoint) |
| `epnum.<case>_own_packets` | a packet arrived on another endpoint (or, in `ep7_ep8`, OUT 8's did not arrive on OUT 4) |
| `host.<case>` | as `_transfers`, seen from the PC |
| `host.base_after_<case>` | the damage outlives a new SET_CONFIGURATION: the page does not say so yet |

What is not predicted is only noted: the supported endpoints next to several
unsupported ones (`host.epnum_notes`). The registers that OUT 13 to 15
overwrite do not read back, so `out13_to_15` cannot check them.
`epnum-high` overwrites the controller's FIFO registers, so run it last, with
nothing unsaved in RAM. If the calculator hangs, the screen names the case.
Both write LEPNUM: fetch it after each scenario.

### When the control endpoint stops answering

The dev program has two diagnostics for a link that stops answering:

- **Register dump.** When the host's vendor OUT request never arrives, it
  notes the controller's state (`NOTE regs ...`): device control and
  address, CX FIFO, the interrupt masks and status, the FIFO maps and
  config, and DMA. A failed echo receive notes the RX status, OUT endpoint 2
  and the FIFO byte counts.
- **CX trace.** `hw/add_cxtrace.py IN.s OUT.s` adds a control-endpoint trace
  to a copy of `usbdrvce.s`. Build that library, and build dev with
  `USBTEST_FLAGS="-DUSBTEST_HW -DUSBTEST_LOG=LDEV -DUSBTEST_CXTRACE"` (its own
  OBJDIR/BINDIR). The log then ends with `NOTE T...` records: code, CX ISR,
  CX FIFO register, an extra byte, timer. The script lists the codes. The
  hooks add cycles, so a timing race can move: B28 failed in both traced
  builds, including one that passed untraced.

Hardware builds of the test programs need the hardware flags (about 14 KB).
A plain `make` (about 2.3 KB, the CEmu build) froze the calculator.

## Linux only: no TI Connect, no usbipd

With the calculator attached to a Linux machine (also a container: a
Proxmox LXC needs `lxc.cgroup2.devices.allow: c 189:* rwm` and
`lxc.mount.entry: /dev/bus/usb dev/bus/usb none bind,optional,create=dir`),
`hw/tilink.c` does TI Connect's part over libticalcs2 (tilp's library):

    sudo apt install libticalcs-dev libticables-dev libtifiles-dev libticonv-dev pkg-config
    cc -O2 -Wall -o tilink hw/tilink.c $(pkg-config --cflags --libs ticalcs2 ticables2 tifiles2 ticonv)
    ./tilink probe                      # OS and hardware version (never the calculator ID)
    ./tilink send clibs.8xg UDEV.8xp UTPARAM.8xv
    ./tilink recv LDEV output/dev-UTLOG.8xv
    ./tilink ls; ./tilink del protprgm UDEV; ./tilink del appvar LDEV

The calculator must be on the home screen (not in Cesium or a program).
Release builds name their log after the program (`LDEV` for `UDEV`, listed
in CHECKLIST.md), so a batch can run back to back; delete a finished batch,
or RAM fills up. `pc_host.py` runs on the same machine: start it, then the
program; it waits for the test device's IDs only, so other USB devices do
not matter. Plug in at REQ plug and press [enter] about 5 s later.

While a hardware build waits for [enter] at a plug request, the prompt row
shows a loop count, the last event and the event count: if the count stops
moving, the library hung; if it moves, the key was not seen.

## Two runs (os-idle, os-device): the OS link after exit

Run 0 uses the library and exits. Then send `UOSLINK.8xv` and
`run1/UTPARAM.8xv` with TI Connect CE, and run the program again: it checks
that the file arrived (R5). Save one UTLOG per run, as
`<scenario>-run0-UTLOG.8xv` and `<scenario>-run1-UTLOG.8xv`.

## stale: B9 on hardware

Send the program with TI Connect CE; that link transfer is what leaves any
stale FIFO status behind. Unplug, then run the program at once.
`stale.no_fifo_events_unplugged` failing is the hardware evidence that B9's
robustness fix waits for.

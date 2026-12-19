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
  because scrolling the home screen from a program garbles it.
- The first line records the system: `NOTE hw os=... boot=... hwver=...
  type=...`. The calculator ID is not logged, nor the flash wait states:
  their port reads 0 from a program on hardware.

The calculator is not driven from this machine. You send the files with TI
Connect CE or tilp, and start the programs from Cesium (OS 5.5 and later
need arTIfiCE).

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

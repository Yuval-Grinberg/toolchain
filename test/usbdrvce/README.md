# usbdrvce runtime tests

These tests run usbdrvce on an emulated calculator (CEmu) against scripted
USB peers. They are the runtime source of truth for the library's behaviour.

* **Calculator side:** each directory (`init/`, `enum/`, `stale/`, ...) is an
  ordinary CEdev program. Through `common/usbtest.h` it reports `TEST <id>
  PASS|FAIL`, `NOTE`, `REQ <word>` and `DONE` lines on the debug console.
* **Peer side:** `harness/cemu_usb_peer` answers CEmu's `bridge` USB backend
  (CEmu `core/usb/bridge.md`). It has a configurable device model with fault
  injection (`device.py`), a mass-storage model (`msd.py`, used by the
  `msd` scenario for msddrvce), a CDC-ACM serial device (`cdc.py`, used by
  `srl-host` for srldrvce), a hub
  (`hub.py`) with devices behind its ports, and a scriptable host
  (`host.py`) for the calculator in the device role (`dev` and `dev-halt`
  scenarios).
* **Runner:** `run_usb_tests.py` does the following:
  1. Boots CEmu once, loads the libraries and saves the state.
  2. For each scenario in `scenarios.py`, starts from that state, sends and
     launches the program, and answers its `REQ`s (plug, unplug, replug).
  3. Collects the results.

## Requirements

* CEmu's headless runner from the `usb-bandwidth` branch of the CEmu fork: it
  has the bridge backend and holds the bus to its bandwidth, which the
  bandwidth checks need. Build it with debug console output:
  `make -C tests/autotester cemu-headless DEBUG_SUPPORT=1 CPPFLAGS=-DDEBUG_CONSOLE_SUPPORT`
* A TI-84 Plus CE ROM.
* Python 3.8 or later.
* A built toolchain (`make` and `make libs` at the top level, for
  `clibs.8xg`).

## Running

```sh
export AUTOTESTER_ROM=/path/to/rom
python3 run_usb_tests.py --cemu /path/to/cemu-headless --build          # everything
python3 run_usb_tests.py --cemu /path/to/cemu-headless -k enum -v --trace  # one scenario, verbose
python3 -m unittest discover -s harness/tests                        # harness unit tests
```

The exit status is 0 when every test passed or failed as expected.

`-k` selects every scenario whose name contains the text, so `-k bw` runs
all the bandwidth scenarios. Pass `--build` after switching branches or
rebuilding the library: the runner otherwise reuses the test programs
already built in each directory, and binaries built against another
version of the headers fail in misleading ways. `--rom` and `--clibs` can
be given instead of `AUTOTESTER_ROM` and the default `../../clibs.8xg`.

## Scenarios

| Group | Scenarios | What they cover |
|---|---|---|
| Basics | `init`, `enum`, `replug`, `event`, `timer` | init and cleanup, enumeration, unplug and replug, event and timer semantics |
| Transfers | `ctrl`, `bulk`, `intr` | control, bulk and interrupt transfers, errors and retries, interrupt polling |
| Periodic bandwidth | `sched-fs`, `sched-ls` | which full- and low-speed configurations `usb_SetConfiguration()` accepts |
| Hubs | `hub` | devices behind a hub, hub events |
| Device role | `dev`, `dev-dma`, `dev-halt`, `dev-3ep`, `dev-halt-3ep`, `stale`, `stale-fifo` | the calculator as a device under a scripted host; the `-3ep` variants add an unused third endpoint, so the library keeps one block per FIFO instead of two (`dev.fifo_layout` checks which) |
| Long control replies | `dev-desc` | descriptors and app replies of more than one 64-byte packet arrive whole (B30) |
| Several configurations | `dev-configs` | the host can select each configuration of the calculator, and values that do not exist are refused (B29) |
| Unsupported endpoint numbers | `epnum`, `epnum-high` | device-role endpoints 5 to 8, and 9 to 15, fail as the documentation says (B27): a PASS means "as documented", not "works" |
| Shipped examples | `example-timer`, `example-device-echo`, `example-host-echo` | the programs in `examples/library_examples/usbdrvce`, unchanged; the documentation page quotes the last two |
| Drivers | `msd`, `srl-host`, `srl-device` | msddrvce and srldrvce on top of usbdrvce |
| OS | `os-none`, `os-idle`, `os-host`, `os-device`, `hwcheck` | the OS's own link working after the program exits; OS entry points the library calls |
| Performance | `perf`, `perf-6mhz`, `perf-flash10`, `timing` | costs, enumeration timeline, stack and heap use; `timing` checks the harness |
| Bandwidth | `bw-bulk`, `bw-queue`, `bw-ctrl`, `bw-mix`, `bw-dev`, `bw-dev-tight`, `msd-bw`, `srl-bw` | throughput in both roles and through the drivers; `bw-dev-tight` waits with nothing but `usb_HandleEvents()` calls |
| Speed | `hsprobe`, `hsprobe-hs` | whether the device role can run at high speed (it cannot: the port fails to enable) |

Each scenario names its program directory (`program=` in `scenarios.py`);
several scenarios can share one program with different parameters.

**Per-packet trace (`trace_report.py`).** `bwdev` records a trace of each
device-role packet (FIFO status seen, DMA start, DMA done: Timer 2 cycles,
SOF frame number) when the library was built with the trace hooks, which
exist only on the investigation branch `usb/investigate-dev-throughput`
(`--defsym USBDRVCE_TRACE=1`). `python3 trace_report.py UTRACE.8xv` (from
the calculator) or `trace_report.py <log> --scenario bw-dev-tight` (CEmu)
prints per-packet periods, the DMA time and packets per frame. On a wrong
OUT chunk `bwdev` also logs a packet map: which 64-byte packet of the
reference each packet of the chunk holds.

## Timing and metrics

A test reports a measurement as `METRIC <id> <value> <unit>`. The macros for
it are in `common/usbtest.h`:

* **Stopwatch:** `usbtest_stopwatch_start()` starts it, and
  `TIME_BEGIN(t)` … `TIME_END(t, "id")` time a block of code. The stopwatch
  is Timer 1 counting CPU cycles, independent of the library under test (which
  uses Timer 2), so it works before `usb_Init` too. The cost of reading it is
  calibrated away.
* **`METRIC(id, value, unit)`:** for fixed work, which must match the
  baseline exactly, since emulated runs are deterministic.
* **`METRIC_TOL(..., "0.03")`:** for windows that wait for time to pass.
  Their phase against the counters shifts with unrelated code changes.
* **CPU busy share:** `usbtest_sync("begin:x")` … `usbtest_sync("end:x")`
  makes the runner report `x.cpu_busy` (permille of the window not spent
  halted, from CEmu's halted-cycle counter) and `x.window_cycles`.
* **Parameters:** `usbtest_param("name", default)` asks the runner for a
  value. It comes from the scenario's `params` or from `--param name=value`.
* **Bus side:** the bridge stamps every event with the controller's
  FRINDEX, so a peer model can record when the host actually polled it. A
  scenario's `post_check` can then yield `("metric", id, value, unit, tol)`
  along with its test results. The `intr` scenario reports the polling gap of
  each interrupt endpoint this way.

The runner writes every metric to `metrics.json` in the work directory and
compares the metrics with `perf-baseline.json`. Each entry there has a value, a
unit, a tolerance and a direction (`lower` or `higher` is better).

* **`--perf`:** fails the run on any metric worse than its tolerance allows.
* **`--update-baseline`:** records the current values of *every* metric of
  the run, including report-only ones that moved for unrelated reasons.
  Review the diff, and keep only the entries the change explains: revert
  the rest, or copy single values from `metrics.json` into the baseline by
  hand.

The performance tables of `docs/libraries/usbdrvce.rst` come from the
baseline. After changing it, run `./perf_doc.py` to regenerate
`docs/libraries/usbdrvce-perf.txt`; `./perf_doc.py --check` fails while that
file is out of date.

`python3 doc_samples.py` compiles the code samples of the documentation with
`ez80-clang -fsyntax-only -Wall -Wextra -Werror` against this tree's
headers: the Doxygen `\code` blocks of `usbdrvce.h`, `msddrvce.h` and
`srldrvce.h`, and the C code blocks of their rst pages. A sample with an
`#include` is compiled as written; any other is compiled as a function body
after `#include <usbdrvce.h>`, with `hub` and `handle()` declared. It needs
the CEdev `bin` directory on `PATH` (or `--cc`). The code in the page's
"Getting started" section is not among them: it is included from the
`host_echo` and `device_echo` examples, which their scenarios build and run.

The `timing` scenario checks the harness itself. To see a regression
caught:

```sh
python3 run_usb_tests.py --cemu ... -k timing --perf --param slowdown_cycles=48000
```

That run must fail on `timing/work` alone.

The `perf` scenarios are the Phase 3b baseline. They measure init, enumeration, control, bulk, idle-call and stack costs. The peer's bus timeline (`Peer.timeline`, FRINDEX of each reset and SETUP) gives the reset pulse, reset recovery and SET_ADDRESS recovery, which are checked against USB 2.0's minimums. `perf-6mhz` and `perf-flash10` repeat the enumeration at 6 MHz and with older flash timing (`Scenario.headless_setup`).

Metrics bound to the USB frame phase are report-only (tolerance 1.0). A CPU-busy window can carry a tolerance in its end label: `usbtest_sync("end:x@0.25")`.

`usbtest_profile(true|false, "label")` profiles the library's code between the two calls. The runner finds where LibLoad put usbdrvce and maps CEmu's `pc-profile` to the symbols of `src/usbdrvce/usbdrvce.o` (`harness/libprofile.py`; needs the CEdev binutils on PATH). It writes `<scenario>-<label>-profile.txt` (cycles per function) to the work directory. The object must match the library under test; the runner checks this.

`harness/tests/check_pc_profile.py` checks CEmu's `pc-profile` (a cycle
profile by instruction address) against a fixed loop (`profcal/`).

## Expected failures

`scenarios.py` maps some test ids to an audit item: a known bug or a
mismatch between the docs and the code. Those tests are reported as `XFAIL`.
A fix removes its entry, and from then on the test must pass. An expected
failure that unexpectedly passes is reported as `XPASS` and fails the run.

A scenario can launch its program more than once (`runs`). The program reads
the launch index as parameter `run`, and `between_runs(ctx, run)` acts on the
calculator in between. The `os-*` scenarios use this to send a file over the
OS's own link after the program has called `usb_Cleanup` and exited, and the
second launch checks that it arrived.

A scenario that is expected to hang (the program never reports `DONE`) maps
`<scenario>` to its audit item, as `dev-halt` does for B17. Give such a test
its own scenario, so the hang does not hide other results.

## Determinism

Every exchange with the peer is synchronous. The runner waits for each
console line with the headless `mark` command, and it fixes CEmu's random
seed (`--seed`, default 1). Repeated runs therefore give identical results. To
replay a failure, run the same scenario with the same seed.

## Real hardware

See `hw/README.md`: the same programs, built with `-DUSBTEST_HW`, log to an
AppVar on a calculator. `run_usb_tests.py --hw-mode` checks that build in
CEmu.

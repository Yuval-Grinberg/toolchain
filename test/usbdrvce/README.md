# usbdrvce runtime tests

These tests run usbdrvce on an emulated calculator (CEmu) against scripted
USB peers. They are the runtime source of truth for the library's behaviour.

* **Calculator side:** each directory (`init/`, `enum/`, `stale/`, ...) is an
  ordinary CEdev program. Through `common/usbtest.h` it reports `TEST <id>
  PASS|FAIL`, `NOTE`, `REQ <word>` and `DONE` lines on the debug console.
* **Peer side:** `harness/cemu_usb_peer` answers CEmu's `bridge` USB backend
  (CEmu `core/usb/bridge.md`). It has a configurable device model with fault
  injection (`device.py`) and a mass-storage model (`msd.py`).
* **Runner:** `run_usb_tests.py` does the following:
  1. Boots CEmu once, loads the libraries and saves the state.
  2. For each scenario in `scenarios.py`, starts from that state, sends and
     launches the program, and answers its `REQ`s (plug, unplug, replug).
  3. Collects the results.

## Requirements

* CEmu's headless runner with the bridge backend, built with debug console
  output:
  `make -C tests/autotester cemu-headless DEBUG_SUPPORT=1 CPPFLAGS=-DDEBUG_CONSOLE_SUPPORT`
* A TI-84 Plus CE ROM.
* Python 3.8 or later.
* A built toolchain (`make` and `make libs` at the top level, for
  `clibs.8xg`).

## Running

```sh
export AUTOTESTER_ROM=/path/to/rom
./run_usb_tests.py --cemu /path/to/cemu-headless --build          # everything
./run_usb_tests.py --cemu /path/to/cemu-headless -k enum -v --trace  # one scenario, verbose
python3 -m unittest discover -s harness/tests                        # harness unit tests
```

The exit status is 0 when every test passed or failed as expected.

## Expected failures

`scenarios.py` maps some test ids to an audit item: a known bug or a
mismatch between the docs and the code. Those tests are reported as `XFAIL`.
A fix removes its entry, and from then on the test must pass. An expected
failure that unexpectedly passes is reported as `XPASS` and fails the run.

## Determinism

Every exchange with the peer is synchronous. The runner waits for each
console line with the headless `mark` command, and it fixes CEmu's random
seed (`--seed`, default 1). Repeated runs therefore give identical results. To
replay a failure, run the same scenario with the same seed.

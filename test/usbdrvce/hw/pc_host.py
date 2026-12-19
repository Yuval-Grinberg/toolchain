#!/usr/bin/env python3
"""H-dev: be the USB host of a device-role scenario, on the PC the calculator
is plugged into (Linux, or WSL with usbipd-win). Needs pyusb and libusb.

    python3 pc_host.py <scenario> --out <folder>

Start it first, then start the program on the calculator and plug it in at
its "REQ plug" prompt. This waits for the first USB device that appears,
runs the scenario's host script (the same one as in CEmu) against it, and
writes <scenario>-host.json next to the UTLOG for `run_hw_tests.py report`.

Scenarios: dev, dev-halt, srl-device, os-device (dev-dma injects DMA faults
that only CEmu can produce).
"""
from __future__ import annotations

import argparse
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
TESTS = os.path.dirname(HERE)
sys.path[:0] = [HERE, TESTS, os.path.join(TESTS, "harness")]

import scenarios  # noqa: E402
from physical_host import PhysicalHost, usb  # noqa: E402

HW_DEV = ("dev", "dev-halt", "srl-device", "os-device")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("scenario", choices=HW_DEV)
    ap.add_argument("--out", default=".")
    ap.add_argument("--wait", type=int, default=300, help="seconds to wait for the calculator")
    args = ap.parse_args()
    if usb is None:
        print("pyusb is missing: sudo apt install python3-usb")
        return 2
    (sc,) = [s for s in scenarios.ALL if s.name == args.scenario]
    script = sc.factory().script  # the CEmu Host's script
    host = PhysicalHost(script)
    before = host._present()
    print(f"{sc.name}: start the program on the calculator, plug it in at 'REQ plug' and "
          f"attach it to WSL with usbipd. Press [enter] on the calculator only after the "
          f"'device' line below. Waiting {args.wait} s for it...")
    if not host.wait_for_device(before, args.wait):
        print("no new USB device: is usbipd attaching it to WSL (usbipd attach --wsl "
              "--auto-attach --busid <id>)?")
        return 1
    host.run()
    results = {k: [bool(ok), str(detail)] for k, (ok, detail) in host.results.items()
               if k.startswith("host.")}
    out = {"scenario": sc.name, "results": results, "error": host.error,
           "unexpected": host.unexpected}
    os.makedirs(args.out, exist_ok=True)
    path = os.path.join(args.out, f"{sc.name}-host.json")
    with open(path, "w") as f:
        json.dump(out, f, indent=1)
    for test, (ok, detail) in sorted(results.items()):
        print(f"  {'PASS' if ok else 'FAIL':<5} {test}" + ("" if ok else f"  -- {detail}"))
    if host.error:
        print(f"  ERROR {host.error}")
    print(f"wrote {path}; now finish the program and receive its UTLOG")
    return 0


if __name__ == "__main__":
    sys.exit(main())

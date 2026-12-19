#!/usr/bin/env python3
"""Phase 7: run the usbdrvce tests on a real calculator.

The calculator is not driven from here: programs are sent with TI Connect CE
or tilp and started from Cesium (OS 5.5 and later need arTIfiCE). The tests
are the same programs as in CEmu, built with -DUSBTEST_HW: they write their
TEST/NOTE/METRIC/REQ/DONE lines to the AppVar UTLOG and read parameters from
the AppVar UTPARAM (see common/usbtest.h).

  prepare  build the hardware programs and a bundle: for each scenario, the
           program, its UTPARAM and the steps to follow (CHECKLIST.md).
  simulate run a bundle in CEmu as a person would (send, launch, [enter]
           at the end, receive UTLOG): a check of the bundle, and the CEmu
           reference for the metrics of the same build.
  report   read the UTLOG files brought back (<scenario>-UTLOG.8xv) and
           report them like run_usb_tests.py; write hw-report-<os>.md and
           metrics-<os>.json. With --reference (the metrics file of a
           simulate run of the same bundle) each METRIC is shown next to
           CEmu's. Without it, perf-baseline.json is used, which comes from
           -O0 debug builds, so code-bound metrics differ.

H-core (no USB peer): init, timer, timing, hwcheck, example-timer.
"""
from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
from typing import Dict, List

HERE = os.path.dirname(os.path.abspath(__file__))
TESTS = os.path.dirname(HERE)
sys.path.insert(0, TESTS)
sys.path.insert(0, os.path.join(TESTS, "harness"))

import perf  # noqa: E402
import scenarios  # noqa: E402
import tifile  # noqa: E402
from run_usb_tests import METRIC_RE, TEST_RE, Result, apply_expectations  # noqa: E402

H_CORE = ["init", "timer", "timing", "hwcheck", "example-timer"]
# A release build: no debug console on hardware.
HW_RELEASE_ARGS = ["USBTEST_FLAGS=-DUSBTEST_HW", "OBJDIR=obj-hwrel", "BINDIR=bin-hwrel"]


def _scenarios(names: List[str]) -> List[scenarios.Scenario]:
    by_name = {sc.name: sc for sc in scenarios.ALL}
    unknown = [n for n in names if n not in by_name]
    if unknown:
        raise SystemExit(f"unknown scenarios: {unknown}")
    return [by_name[n] for n in names]


def prepare(args) -> None:
    out = os.path.abspath(args.out)
    os.makedirs(out, exist_ok=True)
    steps = ["# usbdrvce hardware run", "",
             "Before you start: back up the calculator (TI Connect CE) and charge it.",
             f"Send `{os.path.basename(args.clibs)}` (the libraries under test) once.", "",
             "For each scenario, in order:",
             "1. Send the files in its folder (the program and UTPARAM).",
             "2. Start the program from Cesium. At a `REQ` prompt, do what it says, then "
             "press [enter] (again if nothing happens: a press is missed while the library "
             "is busy). It ends with a summary: press [enter].",
             "3. Receive the AppVar UTLOG and save it as `<scenario>-UTLOG.8xv` in one "
             "folder, for `run_hw_tests.py report`.", ""]
    shutil.copy(args.clibs, out)
    for i, sc in enumerate(_scenarios(args.select or H_CORE), 1):
        if sc.needs_peer:
            print(f"warning: {sc.name} needs a USB peer (gadget, PC or device)")
        pdir = os.path.join(TESTS, sc.program)
        build = subprocess.run(["make", "-s"] + HW_RELEASE_ARGS, cwd=pdir, text=True,
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        if build.returncode:
            raise SystemExit(f"{sc.program}: build failed\n{build.stdout}")
        bins = [f for f in os.listdir(os.path.join(pdir, "bin-hwrel")) if f.endswith(".8xp")]
        folder = os.path.join(out, f"{i:02d}-{sc.name}")
        os.makedirs(folder, exist_ok=True)
        shutil.copy(os.path.join(pdir, "bin-hwrel", bins[0]), folder)
        with open(os.path.join(folder, "UTPARAM.8xv"), "wb") as f:
            f.write(tifile.params_appvar(dict(sc.params, run=0)))
        steps.append(f"- [ ] {i:02d} `{sc.name}`: run `{bins[0][:-4]}`"
                     + (" (needs a USB peer)" if sc.needs_peer else ""))
        if sc.hw_steps:
            steps.append(f"  {sc.hw_steps}")
    with open(os.path.join(out, "CHECKLIST.md"), "w") as f:
        f.write("\n".join(steps) + "\n")
    print(f"bundle: {out} (see CHECKLIST.md)")


def simulate(args) -> None:
    from cemu_usb_peer import Headless
    bundle, out = os.path.abspath(args.bundle), os.path.abspath(args.out)
    os.makedirs(out, exist_ok=True)
    with Headless(args.cemu, args.rom) as h:
        h.boot(3000)
        h.send(os.path.join(bundle, next(f for f in os.listdir(bundle) if f.endswith(".8xg"))))
        h.run(500)
        for folder in sorted(d for d in os.listdir(bundle) if d[:2].isdigit()):
            (sc,) = _scenarios([folder[3:]])
            files = sorted(os.listdir(os.path.join(bundle, folder)))
            for f in files:
                h.send(os.path.join(bundle, folder, f))
                h.run(200)
            h.cmd(f"launch-asm {next(f for f in files if f.endswith('.8xp'))[:-4]}")
            path = os.path.join(out, f"{sc.name}-UTLOG.8xv")
            # Press [enter] only at the end: on the home screen, [enter] would
            # run the last command again.
            for _ in range(args.timeout):
                h.run(1000)
                if h.cmd(f"receive-file UTLOG {path}", check=False).startswith("OK"):
                    text = tifile.read_appvar(open(path, "rb").read())[1].decode("ascii", "replace")
                    if "\nDONE" in text and f"TEST {sc.expected[0]} " in text:
                        break
            else:
                print(f"{sc.name}: no DONE after {args.timeout} s")
            h.cmd("key enter 100")
            h.run(1000)
            print(sc.name, h.cmd(f"receive-file UTLOG {path}", check=False))


def parse(sc, lines: List[str]):
    seen: Dict[str, Result] = {}
    metrics: List[perf.Metric] = []
    done = None
    for line in lines:
        m = TEST_RE.match(line)
        mm = METRIC_RE.match(line)
        if m:
            seen[m.group(1)] = Result(sc.name, m.group(1), m.group(2), m.group(3))
        elif mm:
            metrics.append(perf.Metric(sc.name, mm.group(1), float(mm.group(2)), mm.group(3),
                                       float(mm.group(4) or 0)))
        elif line.startswith("DONE"):
            done = line
    results: List[Result] = []
    if done is None:
        results.append(Result(sc.name, "<scenario>", "TIMEOUT", "UTLOG has no DONE line"))
    xfail = dict(sc.xfail)
    xfail.update(sc.hw_xfail)
    return apply_expectations(sc, seen, results, xfail), metrics


def report(args) -> int:
    if args.reference:
        reference = json.load(open(args.reference))
        baseline = {k: {"value": v["value"]} for k, v in reference["metrics"].items()}
        ref_label = f"CEmu, same build ({reference['system']})"
    else:
        baseline = perf.load(args.baseline)
        ref_label = "CEmu baseline (debug build)"
    all_results: List[Result] = []
    all_metrics: List[perf.Metric] = []
    system = "unknown"
    for path in args.logs:
        name = os.path.basename(path)
        m = re.match(r"(.+)-UTLOG\.8xv$", name)
        if not m:
            raise SystemExit(f"{path}: expected <scenario>-UTLOG.8xv")
        (sc,) = _scenarios([m.group(1)])
        _, text = tifile.read_appvar(open(path, "rb").read())
        lines = text.decode("ascii", "replace").splitlines()
        hw = next((line[len("NOTE hw "):] for line in lines if line.startswith("NOTE hw ")), None)
        if hw:
            system = hw
        results, metrics = parse(sc, lines)
        all_results += results
        all_metrics += metrics
    counts: Dict[str, int] = {}
    rows = ["# usbdrvce hardware report", "", f"System: `{system}`", "",
            "| Scenario | Test | Outcome | Detail |", "|---|---|---|---|"]
    for r in sorted(all_results, key=lambda r: (r.scenario, r.test)):
        counts[r.outcome] = counts.get(r.outcome, 0) + 1
        if r.outcome != "PASS" or args.verbose:
            print(f"  {r.outcome:<8} {r.test}  -- {r.detail}" if r.detail else f"  {r.outcome:<8} {r.test}")
        rows.append(f"| {r.scenario} | {r.test} | {r.outcome} | {r.detail} |")
    rows += ["", f"| Metric | This run | {ref_label} | Difference |", "|---|---|---|---|"]
    out_metrics = {}
    for mt in all_metrics:
        base = baseline.get(mt.key, {}).get("value")
        diff = f"{(mt.value - base) / base:+.1%}" if base else "-"
        rows.append(f"| {mt.key} | {mt.value:g} {mt.unit} | "
                    f"{'-' if base is None else f'{base:g}'} | {diff} |")
        out_metrics[mt.key] = {"value": mt.value, "unit": mt.unit, "cemu": base}
    os_tag = re.search(r"os=(\S+)", system)
    stem = f"hw-report-{os_tag.group(1) if os_tag else 'unknown'}"
    with open(os.path.join(args.out, stem + ".md"), "w") as f:
        f.write("\n".join(rows) + "\n")
    with open(os.path.join(args.out, stem.replace("hw-report", "metrics") + ".json"), "w") as f:
        json.dump({"system": system, "metrics": out_metrics}, f, indent=1)
    print(f"system: {system}")
    print("summary: " + ", ".join(f"{k}={v}" for k, v in sorted(counts.items())))
    print(f"report: {os.path.join(args.out, stem + '.md')}")
    bad = sum(counts.get(k, 0) for k in ("FAIL", "XPASS", "MISSING", "TIMEOUT", "ERROR"))
    return 1 if bad else 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="command", required=True)
    p = sub.add_parser("prepare", help="build the hardware programs and a bundle")
    p.add_argument("--out", required=True)
    p.add_argument("--clibs", default=os.path.join(TESTS, "..", "..", "clibs.8xg"))
    p.add_argument("-k", dest="select", action="append", default=[],
                   help="scenario name (default: the H-core set)")
    r = sub.add_parser("report", help="report UTLOG files")
    r.add_argument("logs", nargs="+", help="<scenario>-UTLOG.8xv files")
    r.add_argument("--out", default=".")
    r.add_argument("--baseline", default=os.path.join(TESTS, "perf-baseline.json"))
    r.add_argument("--reference", help="metrics-<os>.json of a simulate run of the same bundle")
    s = sub.add_parser("simulate", help="run a bundle in CEmu, as a person would")
    s.add_argument("bundle")
    s.add_argument("--out", required=True)
    s.add_argument("--cemu", default=os.environ.get("CEMU_HEADLESS", "cemu-headless"))
    s.add_argument("--rom", default=os.environ.get("AUTOTESTER_ROM"))
    s.add_argument("--timeout", type=int, default=60, help="seconds per program")
    r.add_argument("-v", "--verbose", action="store_true")
    args = ap.parse_args()
    if args.command == "prepare":
        prepare(args)
        return 0
    if args.command == "simulate":
        simulate(args)
        return 0
    return report(args)


if __name__ == "__main__":
    sys.exit(main())

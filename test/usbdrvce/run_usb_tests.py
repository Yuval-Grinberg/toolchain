#!/usr/bin/env python3
"""Run the usbdrvce runtime test suite in CEmu.

Each scenario pairs a calculator test program (test/usbdrvce/<name>/) with a
USB peer model attached through CEmu's ``bridge`` backend. The calculator
reports over the debug console::

    TEST <id> PASS
    TEST <id> FAIL <detail>
    NOTE <text>          informational, kept in the report
    REQ <word> [arg]     asks the harness to act (plug, unplug, ...)
    DONE <failures>

Usage:
    run_usb_tests.py --cemu PATH/cemu-headless --rom ROM [--build] [-k NAME] [-v]

Exit status is 0 when every test passed or failed as expected (xfail).
"""
from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys
import tempfile
import time
import xml.etree.ElementTree as ET
from dataclasses import dataclass, field
from typing import Dict, List, Optional

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "harness"))

from cemu_usb_peer import BridgeServer, Headless  # noqa: E402
from cemu_usb_peer.headless import HeadlessError  # noqa: E402
import libprofile  # noqa: E402
import perf  # noqa: E402
import scenarios  # noqa: E402

TEST_RE = re.compile(r"^TEST (\S+) (PASS|FAIL)\s*(.*)$")
METRIC_RE = re.compile(r"^METRIC (\S+) (-?[0-9.]+) (\S+)(?: tol=([0-9.]+))?$")


@dataclass
class Result:
    scenario: str
    test: str
    outcome: str  # PASS FAIL XFAIL XPASS MISSING TIMEOUT ERROR
    detail: str = ""


class Context:
    """What a scenario's request handler may use."""

    def __init__(self, headless: Headless, factory, verbose: bool, scenario: str = "",
                 params: Optional[Dict[str, int]] = None):
        self.h = headless
        self.factory = factory
        self.server: Optional[BridgeServer] = None
        self.verbose = verbose
        self.plugs = 0
        self.scenario = scenario
        self.params = params or {}
        self.metrics: List[perf.Metric] = []
        self.syncs: Dict[str, tuple] = {}
        self.done: Optional[str] = None

    def stats(self) -> tuple:
        """(cycles, halted) since power-on."""
        kv = dict(x.split("=", 1) for x in self.h.cmd("stats").split()[2:])
        return int(kv["cycles"]), int(kv["halted"])

    def sync(self, addr: int, label: str, window: int) -> None:
        """Between the begin and end handshakes the calculator only runs the
        measured code, and outside them it never halts (it prints and spins),
        so the halted cycles between the two snapshots are the window's."""
        halted = self.stats()[1]
        kind, _, name = label.partition(":")
        name, _, tol = name.partition("@")
        if kind == "end" and name in self.syncs:
            self.metrics += perf.busy_metrics(self.scenario, name, window,
                                              halted - self.syncs.pop(name),
                                              float(tol) if tol else 0.0)
        elif kind == "begin":
            self.syncs[name] = halted
        self.h.cmd(f"poke {addr:06X} 01")

    def param(self, name: str, addr: int, default: int) -> None:
        """A scenario's or the command line's value; "sym_<name>" is the
        library's absolute symbol <name> from usbdrvce.o (default if absent)."""
        if name.startswith("sym_") and name not in self.params:
            value = libprofile.absolute_symbol(name[4:])
            value = default if value is None else value
        else:
            value = int(self.params.get(name, default))
        self.h.cmd(f"poke {addr + 1:06X} {value & 0xFF:02X}{value >> 8 & 0xFF:02X}{value >> 16 & 0xFF:02X}")
        self.h.cmd(f"poke {addr:06X} 01")

    def plug(self, factory=None) -> None:
        if factory is not None:
            self.factory = factory
        if self.server is None:
            self.server = BridgeServer(lambda: self.factory())
        self.h.usb(f"bridge {self.server.address}")
        self.plugs += 1

    def unplug(self) -> None:
        self.h.usb("disconnect")

    @property
    def model(self):
        return self.server.model if self.server else None

    def close(self) -> None:
        if self.server:
            self.server.close()


def build(program_dir: str, env: Dict[str, str]) -> str:
    subprocess.run(["make", "-s", "debug"], cwd=program_dir, env=env, check=True,
                   stdout=subprocess.DEVNULL)
    bins = [f for f in os.listdir(os.path.join(program_dir, "bin")) if f.endswith(".8xp")]
    if len(bins) != 1:
        raise RuntimeError(f"expected one .8xp in {program_dir}/bin, got {bins}")
    return os.path.join(program_dir, "bin", bins[0])


def make_base_state(args, workdir: str) -> str:
    """Boot once, load the libraries, and save a state every scenario starts from."""
    state = os.path.join(workdir, "base.ce")
    with Headless(args.cemu, args.rom, seed=args.seed) as h:
        h.boot(3000)
        h.send(args.clibs)
        h.run(500)
        h.cmd(f"save-state {state}")
    return state


def _collect(sc, ctx, h: Headless, args, seen: Dict[str, Result], consumed: int) -> int:
    """Run one launch of the program until DONE or the timeout. Sets ctx.done."""
    ctx.done = None
    emulated = 0
    while emulated < sc.timeout_ms and ctx.done is None:
        h.run(sc.slice_ms)
        emulated += sc.slice_ms
        lines = h.debug_lines()
        for line in lines[consumed:]:
            if args.verbose:
                print(f"    | {line}")
            m = TEST_RE.match(line)
            if m:
                r = Result(sc.name, m.group(1), m.group(2), m.group(3))
                seen[r.test] = r
            elif METRIC_RE.match(line):
                mm = METRIC_RE.match(line)
                ctx.metrics.append(perf.Metric(sc.name, mm.group(1), float(mm.group(2)),
                                               mm.group(3), float(mm.group(4) or 0)))
            elif line.startswith("REQ "):
                word, _, rest = line[4:].partition(" ")
                sc.on_request(ctx, word, rest)
            elif line.startswith("DONE"):
                ctx.done = line
        consumed = len(lines)
    return consumed


def run_scenario(sc, program: str, args, state: str, workdir: str, metrics_out=None) -> List[Result]:
    results: List[Result] = []
    seen: Dict[str, Result] = {}
    h = Headless(args.cemu, image=state, seed=sc.seed if sc.seed is not None else args.seed)
    params = dict(sc.params)
    params.update(args.params)
    ctx = Context(h, sc.factory, args.verbose, sc.name, params)
    ctx.factories = sc.factories
    ctx.workdir = workdir
    done = None
    start = time.time()
    try:
        h.send(program)
        h.run(300)
        for command in sc.headless_setup:
            h.cmd(command)
        name = os.path.splitext(os.path.basename(program))[0]
        consumed = 0
        for run in range(sc.runs):
            if run:
                # Between runs the program has exited; the hook acts on the
                # calculator (for example, sends a file over the OS link).
                sc.between_runs(ctx, run)
            ctx.params["run"] = run
            done = None
            consumed = len(h.debug_lines())
            launch(h, name)
            if sc.plug_at_start:
                h.run(sc.plug_delay_ms)
                ctx.plug()
            consumed = _collect(sc, ctx, h, args, seen, consumed)
            done = ctx.done
            if done is None:
                break
        if done is None:
            shot = os.path.join(workdir, f"{sc.name}-timeout.bmp")
            h.cmd(f"screenshot {shot}", check=False)
            regs = h.cmd("regs", check=False)
            results.append(Result(sc.name, "<scenario>", "TIMEOUT",
                                  f"no DONE after {sc.timeout_ms} ms; {regs}; screenshot {shot}"))
        if ctx.server and ctx.server.errors:
            results.append(Result(sc.name, "<peer>", "ERROR", ctx.server.errors[0]))
        if sc.post_check:
            for item in sc.post_check(ctx):
                if item[0] == "metric":
                    _, mid, value, unit, tol = item
                    ctx.metrics.append(perf.Metric(sc.name, mid, value, unit, tol))
                    continue
                test, outcome, detail = item
                seen[test] = Result(sc.name, test, outcome, detail)
    except HeadlessError as e:
        regs = h.cmd("regs", check=False) if h.proc.poll() is None else f"exit {h.proc.returncode}"
        results.append(Result(sc.name, "<scenario>", "ERROR", f"emulator: {e}; {regs}"))
    finally:
        if args.trace and ctx.server:
            path = os.path.join(workdir, f"{sc.name}.trace")
            with open(path, "w") as f:
                f.write("\n".join(ctx.server.trace))
        ctx.close()
        h.close()
    if "<scenario>" in sc.xfail:
        for r in results:
            if r.test == "<scenario>" and r.outcome == "TIMEOUT":
                r.outcome, r.detail = "XFAIL", f"[{sc.xfail['<scenario>']}] {r.detail}"
    for test in sc.expected:
        if test not in seen:
            if test in sc.xfail:
                results.append(Result(sc.name, test, "XFAIL", f"[{sc.xfail[test]}] not reached"))
            else:
                results.append(Result(sc.name, test, "MISSING", "test never reported"))
    for r in seen.values():
        reason = sc.xfail.get(r.test)
        if reason:
            r.outcome = "XFAIL" if r.outcome == "FAIL" else "XPASS"
            r.detail = f"[{reason}] {r.detail}".strip()
        results.append(r)
    if metrics_out is not None:
        metrics_out.extend(ctx.metrics)
    if args.verbose:
        print(f"  ({time.time() - start:.1f}s wall)")
    return results


def launch(h: Headless, name: str, attempts: int = 4) -> None:
    """Start the program and wait for its first console line ("NOTE start").

    Right after a dusb transfer, launching through the OS sometimes ends in
    ERR:UNDEFINED (harness issue H1), so quit the error screen and retry.
    """
    for attempt in range(attempts):
        before = len(h.debug_lines())
        h.launch(name)
        for _ in range(75):
            h.run(20)
            if len(h.debug_lines()) > before:
                return
        h.cmd("key 1")  # 1:Quit on the error screen
        h.run(500 * (attempt + 1))
    raise RuntimeError(f"program {name} never started")


def write_junit(results: List[Result], path: str) -> None:
    suite = ET.Element("testsuite", name="usbdrvce", tests=str(len(results)),
                       failures=str(sum(r.outcome in ("FAIL", "XPASS", "MISSING", "TIMEOUT", "ERROR")
                                        for r in results)))
    for r in results:
        case = ET.SubElement(suite, "testcase", classname=r.scenario, name=r.test)
        if r.outcome in ("FAIL", "XPASS", "MISSING", "TIMEOUT", "ERROR"):
            ET.SubElement(case, "failure", message=r.outcome).text = r.detail
        elif r.outcome == "XFAIL":
            ET.SubElement(case, "skipped", message="expected failure").text = r.detail
    ET.ElementTree(suite).write(path)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[1])
    ap.add_argument("--cemu", default=os.environ.get("CEMU_HEADLESS", "cemu-headless"))
    ap.add_argument("--rom", default=os.environ.get("AUTOTESTER_ROM"))
    ap.add_argument("--clibs", default=os.path.join(HERE, "..", "..", "clibs.8xg"))
    ap.add_argument("--build", action="store_true", help="build test programs first")
    ap.add_argument("-k", dest="select", action="append", default=[],
                    help="run scenarios whose name contains this (repeatable)")
    ap.add_argument("-v", "--verbose", action="store_true")
    ap.add_argument("--trace", action="store_true", help="write peer traces to the work dir")
    ap.add_argument("--seed", type=int, default=1,
                    help="CEMU_SEED for every emulator (reproducible bus noise)")
    ap.add_argument("--workdir", default=None)
    ap.add_argument("--junit", default=None)
    ap.add_argument("--param", action="append", default=[], metavar="NAME=VALUE",
                    help="override a test parameter (REQ param) in every scenario")
    ap.add_argument("--perf", action="store_true",
                    help="fail on metrics worse than the baseline beyond its tolerance")
    ap.add_argument("--baseline", default=os.path.join(HERE, "perf-baseline.json"))
    ap.add_argument("--update-baseline", action="store_true",
                    help="write this run's metrics into the baseline")
    args = ap.parse_args()
    args.params = dict(p.split("=", 1) for p in args.param)
    if not args.rom:
        ap.error("--rom (or AUTOTESTER_ROM) is required")

    workdir = args.workdir or tempfile.mkdtemp(prefix="usbdrvce-tests-")
    os.makedirs(workdir, exist_ok=True)
    selected = [s for s in scenarios.ALL
                if not args.select or any(k in s.name for k in args.select)]
    programs: Dict[str, str] = {}
    for sc in selected:
        pdir = os.path.join(HERE, sc.program)
        if sc.program not in programs:
            programs[sc.program] = (build(pdir, os.environ.copy()) if args.build
                                    else _existing(pdir))
    state = make_base_state(args, workdir)

    results: List[Result] = []
    metrics: List[perf.Metric] = []
    for sc in selected:
        print(f"== {sc.name}")
        rs = run_scenario(sc, programs[sc.program], args, state, workdir, metrics)
        for r in sorted(rs, key=lambda r: r.test):
            print(f"  {r.outcome:8} {r.test}" + (f"  -- {r.detail}" if r.detail else ""))
        results.extend(rs)

    if metrics:
        perf.write(os.path.join(workdir, "metrics.json"), metrics)
        baseline = perf.load(args.baseline)
        print("\nmetrics:")
        for key, verdict, detail in perf.compare(metrics, baseline):
            print(f"  {verdict:6} {key}  {detail}")
            if args.perf and verdict == "WORSE":
                results.append(Result(key.split("/")[0], key, "FAIL", f"perf: {detail}"))
        if args.update_baseline:
            perf.save(args.baseline, metrics, baseline)
            print(f"baseline updated: {args.baseline}")

    counts: Dict[str, int] = {}
    for r in results:
        counts[r.outcome] = counts.get(r.outcome, 0) + 1
    print("\nsummary: " + ", ".join(f"{k}={v}" for k, v in sorted(counts.items())))
    print(f"work dir: {workdir}")
    if args.junit:
        write_junit(results, args.junit)
    bad = sum(counts.get(k, 0) for k in ("FAIL", "XPASS", "MISSING", "TIMEOUT", "ERROR"))
    return 1 if bad else 0


def _existing(pdir: str) -> str:
    bindir = os.path.join(pdir, "bin")
    bins = [f for f in os.listdir(bindir) if f.endswith(".8xp")] if os.path.isdir(bindir) else []
    if len(bins) != 1:
        raise SystemExit(f"{pdir}: not built (use --build)")
    return os.path.join(bindir, bins[0])


if __name__ == "__main__":
    sys.exit(main())

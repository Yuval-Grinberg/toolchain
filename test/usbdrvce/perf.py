"""Metrics collected from test runs and their comparison with a baseline.

A metric is identified as "<scenario>/<id>" and has a value and a unit.
The baseline (perf-baseline.json) stores, for each metric:
  value      the reference value
  unit       cycles, us, bytes, B/s, permille, frames, ...
  tolerance  allowed relative change before it counts (0 = exact)
  better     "lower" or "higher"
Emulated runs are deterministic per seed, so CPU costs default to tolerance 0.
"""
from __future__ import annotations

import json
from dataclasses import dataclass
from typing import Dict, List, Optional, Tuple

HIGHER_IS_BETTER = {"B/s"}
# permille shares and rates where more is better, and bus gaps that USB 2.0
# bounds from below (a shorter gap is the risk; perf.* tests check the minimum
# itself)
HIGHER_IS_BETTER_IDS = ("_on_time", "_per_frame_x100", "reset_pulse_ms_x100",
                        "recovery_ms_x100")
DEFAULT_TOLERANCE = {"B/s": 0.02, "permille": 0.02}


@dataclass
class Metric:
    scenario: str
    id: str
    value: float
    unit: str
    tolerance: float = 0.0  # declared by the test (METRIC_TOL); 0 = unit default

    @property
    def key(self) -> str:
        return f"{self.scenario}/{self.id}"


def load(path: str) -> Dict[str, dict]:
    try:
        with open(path) as f:
            return json.load(f)
    except FileNotFoundError:
        return {}


def save(path: str, metrics: List[Metric], old: Dict[str, dict]) -> None:
    """Rewrite the baseline with current values, keeping tolerances and the
    entries of scenarios that did not run."""
    out = dict(old)
    for m in metrics:
        prev = old.get(m.key, {})
        out[m.key] = {
            "value": m.value,
            "unit": m.unit,
            "tolerance": prev.get("tolerance",
                                  m.tolerance or DEFAULT_TOLERANCE.get(m.unit, 0.0)),
            "better": prev.get("better", "higher" if m.unit in HIGHER_IS_BETTER or
                               m.id.endswith(HIGHER_IS_BETTER_IDS) else "lower"),
        }
    with open(path, "w") as f:
        json.dump(dict(sorted(out.items())), f, indent=1)
        f.write("\n")


def compare(metrics: List[Metric], baseline: Dict[str, dict]) -> List[Tuple[str, str, str]]:
    """Returns (key, verdict, detail) with verdict in WORSE, BETTER, SAME, NEW.
    A unit change counts as WORSE (the comparison is meaningless)."""
    out = []
    for m in metrics:
        ref = baseline.get(m.key)
        if ref is None:
            out.append((m.key, "NEW", f"{m.value:g} {m.unit}"))
            continue
        if ref["unit"] != m.unit:
            out.append((m.key, "WORSE", f"unit {ref['unit']} -> {m.unit}"))
            continue
        base = ref["value"]
        tol = ref.get("tolerance", 0.0)
        if not base and tol >= 1.0:
            change = 0.0  # report-only against a zero baseline
        else:
            change = (m.value - base) / base if base else (0.0 if m.value == base else float("inf"))
        if ref.get("better", "lower") == "higher":
            change = -change
        detail = f"{base:g} -> {m.value:g} {m.unit} ({change:+.1%} worse)" if change > 0 else \
                 f"{base:g} -> {m.value:g} {m.unit} ({-change:.1%} better)"
        if change > tol:
            out.append((m.key, "WORSE", detail))
        elif change < -tol:
            out.append((m.key, "BETTER", detail))
        else:
            out.append((m.key, "SAME", detail))
    return out


def write(path: str, metrics: List[Metric]) -> None:
    with open(path, "w") as f:
        json.dump({m.key: {"value": m.value, "unit": m.unit} for m in metrics}, f, indent=1,
                  sort_keys=True)
        f.write("\n")


def busy_metrics(scenario: str, label: str, window: int, halted: int,
                 tolerance: float = 0.0) -> List[Metric]:
    """CPU busy share of a window of `window` cycles with `halted` of them halted.
    tolerance (from "end:<label>@<tol>") covers windows bound to the USB frame,
    whose length and busy share move with the frame phase when code changes."""
    busy = round(1000 * (window - halted) / window) if window else 0
    # windows end on time-based conditions, so their length is not exact
    return [Metric(scenario, f"{label}.cpu_busy", busy, "permille", tolerance),
            Metric(scenario, f"{label}.window_cycles", window, "cycles", tolerance or 0.02)]

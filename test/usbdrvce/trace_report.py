#!/usr/bin/env python3
"""Per-packet report of a usbdrvce trace (throughput investigation, step 3).

Input, either:
- the calculator's AppVar UTRACE (bwdev with a USBDRVCE_TRACE library):
      trace_report.py UTRACE.8xv
- a verbose CEmu run (run_usb_tests.py -v) and the scenario to read:
      trace_report.py run.log --scenario bw-dev

A record is 8 bytes (usbdrvce.s, TRACE): code, Timer 2 counter bits 0-23
(CPU cycles at 48 MHz), SOF frame number register bits 0-15 (frame number
in bits 0-10), usb_HandleEvents call count bits 0-15.  Codes: 0x1n FIFO n
OUT status seen, 0x2n FIFO n IN status seen, 0x30 DMA start, 0x40 DMA done.

A packet is a "seen" record followed by DMA start and done.  For each
packet the report gives:
- handle: seen -> DMA done (the library's per-packet work up to the end
  of the DMA);
- dma: DMA start -> done;
- gap: DMA done -> the next packet seen (the FIFO is free; waiting for the
  host, the bus or the next usb_HandleEvents call);
- polls: usb_HandleEvents calls during the gap (0 or 1: the next packet
  was already there; more: the library polled and found nothing);
- period: seen -> next seen, which sets the rate.
"""
import argparse
import os
import re
import statistics
import sys
from collections import Counter

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "harness"))

MHZ = 48
SEEN_OUT, SEEN_IN, DMA_START, DMA_DONE = 0x10, 0x20, 0x30, 0x40


def records(blob: bytes):
    for i in range(0, len(blob) - 7, 8):
        r = blob[i:i + 8]
        yield (r[0], int.from_bytes(r[1:4], "little"), int.from_bytes(r[4:6], "little") & 0x7FF,
               int.from_bytes(r[6:8], "little"))


def from_appvar(path):
    import tifile
    _, data = tifile.read_appvar(open(path, "rb").read())
    if data[:4] != b"UTR1":
        sys.exit(f"{path}: not a UTRACE AppVar")
    n_out = int.from_bytes(data[4:7], "little")
    n_in = int.from_bytes(data[7:10], "little")
    return {"out": data[10:10 + n_out], "in": data[10 + n_out:10 + n_out + n_in]}


def from_log(path, scenario):
    blobs = {0: bytearray(), 1: bytearray()}
    current = None
    for line in open(path, errors="replace"):
        m = re.match(r"== (\S+)", line)
        if m:
            current = m.group(1)
            continue
        m = re.search(r"TRACE (\d) ([0-9A-F]{4}) ([0-9A-F]+)", line)
        if m and current == scenario:
            blobs[int(m.group(1))] += bytes.fromhex(m.group(3))
    return {"out": bytes(blobs[0]), "in": bytes(blobs[1])}


def packets(blob: bytes):
    """[(seen, start, done, frame, polls_at_seen, polls_at_done)]; records
    that do not form seen -> start -> done are skipped."""
    out, pending = [], None
    for code, t, frame, polls in records(blob):
        kind = code & 0xF0
        if kind in (SEEN_OUT, SEEN_IN):
            pending = [t, None, None, frame, polls, None]
        elif kind == DMA_START and pending and pending[1] is None:
            pending[1] = t
        elif kind == DMA_DONE and pending and pending[1] is not None:
            pending[2], pending[5] = t, polls
            out.append(tuple(pending))
            pending = None
    return out


def delta(a, b):
    return (b - a) & 0xFFFFFF


def us(cycles):
    return cycles / MHZ


def summary(name, values):
    if not values:
        return f"  {name:<8} -"
    q = statistics.quantiles(values, n=20) if len(values) >= 20 else [min(values)] * 19
    return (f"  {name:<8} median {us(statistics.median(values)):7.1f} us   "
            f"p5 {us(q[0]):7.1f}   p95 {us(q[18]):7.1f}   mean {us(statistics.mean(values)):7.1f}")


def histogram(values, width_us=10, top_us=300):
    bins = Counter(min(int(us(v) // width_us), top_us // width_us) for v in values)
    peak = max(bins.values()) if bins else 1
    lines = []
    for b in range(top_us // width_us + 1):
        n = bins.get(b, 0)
        if not n:
            continue
        label = f">={top_us}" if b == top_us // width_us else f"{b * width_us:3d}-{b * width_us + width_us - 1:3d}"
        lines.append(f"    {label:>8} us {n:5d} {'#' * round(40 * n / peak)}")
    return "\n".join(lines)


def report(direction, blob, skip):
    pk = packets(blob)
    print(f"\n{direction.upper()}: {len(blob) // 8} records, {len(pk)} packets"
          f" (the first {skip} skipped)")
    pk = pk[skip:]
    if len(pk) < 2:
        print("  too few packets")
        return
    handle = [delta(p[0], p[2]) for p in pk]
    dma = [delta(p[1], p[2]) for p in pk]
    gap = [delta(a[2], b[0]) for a, b in zip(pk, pk[1:])]
    period = [delta(a[0], b[0]) for a, b in zip(pk, pk[1:])]
    polls = [(b[4] - a[5]) & 0xFFFF for a, b in zip(pk, pk[1:])]
    total = sum(period)
    print(f"  rate     {64 * len(period) / (total / (MHZ * 1e6)) / 1000:.0f} KB/s over "
          f"{len(period)} packets ({us(total) / 1000:.1f} ms), 64-byte packets assumed")
    for name, values in (("period", period), ("handle", handle), ("dma", dma), ("gap", gap)):
        print(summary(name, values))
    print(f"  share    handle {100 * sum(handle[1:]) / total:.0f} %, "
          f"gap {100 * sum(gap) / total:.0f} %")
    pc = Counter(min(p, 5) for p in polls)
    print("  polls in gap: " + ", ".join(f"{k if k < 5 else '5+'}: {pc[k]}" for k in sorted(pc)))
    frames = Counter(p[3] for p in pk)
    per_frame = Counter(frames.values())
    print("  packets per frame: " + ", ".join(f"{k}: {per_frame[k]} frames" for k in sorted(per_frame)))
    print("  gap histogram (10 us bins):")
    print(histogram(gap))


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("source", help="UTRACE .8xv, or a verbose run log")
    ap.add_argument("--scenario", help="with a run log: the scenario to read")
    ap.add_argument("--skip", type=int, default=64,
                    help="packets to skip at the start of each stream (default 64: the first chunk)")
    args = ap.parse_args()
    if args.source.lower().endswith(".8xv"):
        blobs = from_appvar(args.source)
    else:
        if not args.scenario:
            ap.error("--scenario is needed with a run log")
        blobs = from_log(args.source, args.scenario)
    for direction in ("out", "in"):
        report(direction, blobs[direction], args.skip)
    return 0


if __name__ == "__main__":
    sys.exit(main())

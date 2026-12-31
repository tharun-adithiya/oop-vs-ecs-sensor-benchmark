#!/usr/bin/env python3
"""Summary of a candump trace (at most 30 lines), or the difference between two traces.

  scripts/trace_stats.py traces/ego_run1.candump
  scripts/trace_stats.py run1.candump --compare run2.candump
"""
import argparse
import hashlib
from collections import Counter
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parent.parent
WINDOW_US = 10_000


def load_signals(path):
    doc = yaml.safe_load(Path(path).read_text())
    return {s["can_id"]: s for s in doc["signals"]}, doc.get("injected", [])


def load_trace(path):
    """List of (time in integer microseconds, CAN ID, raw uint16)."""
    frames = []
    for line in Path(path).read_text().splitlines():
        stamp, _, frame = line.split()
        sec, frac = stamp.strip("()").split(".")
        can_id, data = frame.split("#")
        frames.append((int(sec) * 1_000_000 + int(frac.ljust(6, "0")), int(can_id, 16),
                       int.from_bytes(bytes.fromhex(data[:4]), "little")))
    return frames


def value(sig, raw):
    return raw * sig["scale"] + sig["offset"]


def compare(a, b, signals):
    keys_a, keys_b = {f[:2]: f[2] for f in a}, {f[:2]: f[2] for f in b}
    print(f"frames {len(a)} vs {len(b)}, present in only one trace: {len(keys_a.keys() ^ keys_b.keys())}")
    steps, count = Counter(), Counter()
    for key in keys_a.keys() & keys_b.keys():
        d = abs(keys_a[key] - keys_b[key])
        if d:
            count[key[1]] += 1
            steps[key[1]] = max(steps[key[1]], d)
    print(f"frames with a different value: {sum(count.values())}, in {len(count)} of {len(signals)} signals")
    for cid, d in steps.most_common(20):
        s = signals[cid]
        print(f"  {s['name']:16s} largest {d} steps = {d * s['scale']:.4g} {s['unit']}, {count[cid]} frames")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("trace")
    ap.add_argument("--signals", default=ROOT / "config/signals_ego.yaml")
    ap.add_argument("--compare", metavar="TRACE")
    args = ap.parse_args()
    signals, injected = load_signals(args.signals)
    frames = load_trace(args.trace)
    if args.compare:
        compare(frames, load_trace(args.compare), signals)
        return

    t0, t1 = frames[0][0], frames[-1][0]
    windows = Counter((t - t0) // WINDOW_US for t, _, _ in frames)
    n_win = (t1 - t0) // WINDOW_US + 1
    per = sorted(windows.get(i, 0) for i in range(n_win))
    span = n_win * WINDOW_US / 1e6
    print(f"{args.trace}: {len(frames)} frames, {span:.2f} s from {t0 / 1e6:.6f}, "
          f"sha256 {hashlib.sha256(Path(args.trace).read_bytes()).hexdigest()[:16]}...")
    print(f"frames per 10 ms window: min {per[0]}, p50 {per[n_win // 2]}, p99 {per[int(n_win * 0.99)]}, max {per[-1]}")
    for p in sorted({s["period_ms"] for s in signals.values()}):
        ids = [c for c, s in signals.items() if s["period_ms"] == p]
        n = sum(1 for f in frames if f[1] in ids)
        print(f"  {p:3d} ms group: {len(ids)} signals, {n} frames, {n / span / len(ids):.2f} Hz per signal")
    for f in injected:
        what = (f"no frames {f['start_s']}-{f['end_s']} s" if f["kind"] == "dropout"
                else f"raw 0x{f['raw']:X} at {f['time_s']} s (left out of the range below)")
        print(f"  injected: {f['signal']} {f['kind']}, {what}")

    values, faults = {}, {(f["signal"], f["raw"]) for f in injected if f["kind"] == "raw_value"}
    for _, cid, raw in frames:
        s = signals[cid]
        if (s["name"], raw) not in faults:
            values.setdefault(cid, []).append(value(s, raw))
    cells = []
    for cid, s in signals.items():
        lo, hi = min(values[cid]), max(values[cid])
        mark = "" if s["valid_range"][0] <= lo and hi <= s["valid_range"][1] else " OUT"
        cells.append(f"{s['name']:15s} {lo:8.2f} ..{hi:8.2f} {s['unit']}{mark}")
    print("value ranges (OUT = outside the valid range in the YAML):")
    half = (len(cells) + 1) // 2
    for i in range(half):
        print(f"  {cells[i]:44s}" + (f"| {cells[i + half]}" if i + half < len(cells) else ""))


if __name__ == "__main__":
    main()

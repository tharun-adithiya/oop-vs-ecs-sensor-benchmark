#!/usr/bin/env python3
"""Checks a recorded trace against its signal table: IDs, order, timing and injected faults."""
import re
import sys
from collections import defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT / "scripts"))
from trace_stats import load_signals, load_trace  # noqa: E402

BASE_US = 1000 * 1_000_000
DURATION_US = 60 * 1_000_000

yaml_path = ROOT / "config/signals_ego.yaml"
trace_path = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "traces/ego_run1.candump"
signals, injected = load_signals(yaml_path)
frames = load_trace(trace_path)
errors = []


def check(ok, text):
    if not ok:
        errors.append(text)


ids = re.findall(r"can_id:\s*(\S+)", yaml_path.read_text())
check(all(i.startswith("0x") for i in ids), "CAN IDs in the YAML must be written as 0x...")
check(len(set(ids)) == len(ids), "duplicate CAN IDs in the YAML")
check({f[1] for f in frames} == set(signals), "CAN IDs in the trace differ from the YAML")
check(all(a[:2] < b[:2] for a, b in zip(frames, frames[1:])), "frames not strictly ordered by time, then CAN ID")

by_id = defaultdict(dict)
for t, cid, raw in frames:
    by_id[cid][t - BASE_US] = raw
for cid, s in signals.items():
    expected = set(range(s["phase_ms"] * 1000, DURATION_US, s["period_ms"] * 1000))
    faults = {}
    for f in injected:
        if f["signal"] != s["name"]:
            continue
        if f["kind"] == "dropout":
            expected -= set(range(round(f["start_s"] * 1e6), round(f["end_s"] * 1e6)))
        else:
            faults[round(f["time_s"] * 1e6)] = f["raw"]
    check(set(by_id[cid]) == expected, f"{s['name']}: sample times differ from period, phase and dropout")
    check({t: r for t, r in by_id[cid].items() if r == 0xFFFF} == faults, f"{s['name']}: unexpected 0xFFFF values")

fixture = ROOT / "tests/data/mini_trace.candump"
if len(sys.argv) == 1:
    lines = [l for l in trace_path.read_text().splitlines()
             if 1030.5 <= float(l[1:l.index(")")]) < 1032.0]
    check(fixture.read_text().splitlines() == lines, "mini_trace.candump is not the 1030.5-1032.0 s slice of the trace")

for e in errors:
    print("[FAIL]", e)
print(f"{trace_path.name}: {len(frames)} frames, {len(signals)} signals, {'FAILED' if errors else 'ok'}")
sys.exit(1 if errors else 0)

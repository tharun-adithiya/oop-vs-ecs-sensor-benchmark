#!/usr/bin/env python3
"""ns per toggle and ns per consumed element for low churn at N=250k.

Toggle counts are not stored in the CSV. They are derived from (N, D, C) with the
same rule as ChurnSchedule (include/bench/ChurnSchedule.hpp:36-60).
"""
import argparse
import csv
import sys
from pathlib import Path

N = 250_000
NEEDED = ["env_valid", "pipeline", "stage", "num_sensors", "density_pct", "churn_pct", "median_p50_ns"]


def schedule(n, d, c):
    """Return (alerted channels M, toggled pairs K per tick)."""
    m = n * d // 100
    if d > 0 and n > 1 and m == 0:
        m = 1
    m = min(m, n)
    if n == 0 or m == 0 or m == n or c == 0:
        return m, 0
    return m, min(max(1, m * c // 100), m, n - m)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--results", default="results_hardened", help="directory with churn summary CSV(s)")
    ap.add_argument("--file", default="churn_low_summary.csv")
    args = ap.parse_args()

    path = Path(args.results) / args.file
    with open(path, newline="") as f:
        reader = csv.DictReader(f)
        missing = [c for c in NEEDED if c not in (reader.fieldnames or [])]
        if missing:
            sys.exit(f"{path}: cannot derive toggle counts, missing columns: {', '.join(missing)}")
        cells = {}
        for row in reader:
            n, d, c = (int(float(row[k])) for k in ("num_sensors", "density_pct", "churn_pct"))
            if row["env_valid"] != "VALID" or n != N or d > 5 or c > 5 or row["stage"] not in ("toggle", "consume"):
                continue
            key = (row["pipeline"], d, c, row["stage"])
            if key in cells:
                sys.exit(f"{path}: more than one VALID row for {key}")
            cells[key] = float(row["median_p50_ns"])

    if not cells:
        sys.exit(f"{path}: no VALID churn rows at N={N} with D<=5, C<=5")

    points = sorted({(d, c) for _, d, c, _ in cells})
    print(f"ns per toggle / ns per consumed element, N={N:,}, source {path}\n")
    head = [f"D={d}% C={c}% ({2 * schedule(N, d, c)[1]} toggles)" for d, c in points]
    print("| Variant | " + " | ".join(head) + " |")
    print("|---" * (len(points) + 1) + "|")
    for pipe in sorted({p for p, _, _, _ in cells}):
        out = []
        for d, c in points:
            m, k = schedule(N, d, c)
            toggle = cells.get((pipe, d, c, "toggle"))
            consume = cells.get((pipe, d, c, "consume"))
            a = "NA" if toggle is None or k == 0 else f"{toggle / (2 * k):.1f}"
            b = "NA" if consume is None or m == 0 else f"{consume / m:.2f}"
            out.append(f"{a} / {b}")
        print(f"| `{pipe}` | " + " | ".join(out) + " |")
    print("\nConsumed element = alerted channel (M); full-scan variants visit all N.")


if __name__ == "__main__":
    main()

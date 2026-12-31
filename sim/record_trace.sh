#!/usr/bin/env bash
# Record one 60 s trace: sim/record_trace.sh [--no-faults] <out.candump>
# Needs the recorder: see the build line in sim/CMakeLists.txt.
set -eu
FAULTS=()
if [ "${1:-}" = --no-faults ]; then FAULTS=(--no-faults); shift; fi
[ $# -eq 1 ] || { echo "usage: $0 [--no-faults] <out.candump>" >&2; exit 2; }
SIM_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT="$(realpath -m "$1")"
export SIM_LOG_DIR="${SIM_LOG_DIR:-/tmp/slb_sim}"
mkdir -p "$SIM_LOG_DIR"

# Scenario constants and driver commands, from the same functions the Gazebo driver uses.
PYTHONDONTWRITEBYTECODE=1 PYTHONPATH="$SIM_DIR" python3 - >"$SIM_LOG_DIR/commands.txt" <<'PY'
import drive_profile as p
print(p.LEAD_IN_S, p.DURATION_S, *(c for o in p.OBSTACLES for c in o))
for i in range(int(p.DURATION_S * 1000) // p.CMD_PERIOD_MS):
    t = i * p.CMD_PERIOD_MS / 1000.0
    print(repr(p.ego_speed(t)), repr(p.ego_yaw_rate(t)))
PY

rm -f "$OUT.tmp"
"$SIM_DIR/run_scenario.sh" "$SIM_DIR/build/trace_recorder" "$SIM_DIR/../config/signals_ego.yaml" "$SIM_LOG_DIR/commands.txt" "$OUT.tmp" "${FAULTS[@]}"
tail -5 "$SIM_LOG_DIR/client.log"
[ -s "$OUT.tmp" ] || { echo "no trace written, see $SIM_LOG_DIR" >&2; exit 1; }
mv "$OUT.tmp" "$OUT"
sha256sum "$OUT"

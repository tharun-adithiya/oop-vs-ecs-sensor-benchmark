#!/usr/bin/env bash
# Run the scenario headless, with an optional client command that ends by itself:
#   sim/run_scenario.sh [client command ...]
# Logs go to $SIM_LOG_DIR (default /tmp/slb_sim). Only process groups started here are stopped.
set -u
SIM_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
LOG="${SIM_LOG_DIR:-/tmp/slb_sim}"
SIM_MS=$(python3 -c "import sys; sys.dont_write_bytecode = True; sys.path.insert(0, '$SIM_DIR'); import drive_profile as p; print(int((p.LEAD_IN_S + p.DURATION_S + 1) * 1000))")
WALL_LIMIT=180
STEP_HZ="${SIM_STEP_HZ:-4000}"  # steps per wall second; 1000 = real time
# Matches the Gazebo program itself, not shells whose arguments mention it.
GZ_PROC='^([^ ]*ruby[^ ]* )?[^ ]*gz[ -]sim'
mkdir -p "$LOG"

set +u; source /opt/ros/lyrical/setup.bash; set -u
export GZ_IP=127.0.0.1 GZ_PARTITION="slb_$$" ROS_DOMAIN_ID="${ROS_DOMAIN_ID:-77}"
export GZ_SIM_SYSTEM_PLUGIN_PATH="$SIM_DIR${GZ_SIM_SYSTEM_PLUGIN_PATH:+:$GZ_SIM_SYSTEM_PLUGIN_PATH}"
export PYTHONPATH="$SIM_DIR${PYTHONPATH:+:$PYTHONPATH}" PYTHONDONTWRITEBYTECODE=1

echo "gz processes before: $(pgrep -fc "$GZ_PROC")"
if pgrep -f "$GZ_PROC" >/dev/null; then
    echo "Gazebo is already running; not starting another one." >&2
    exit 1
fi

pids=()
cleanup() {
    for p in "${pids[@]}"; do kill -TERM -- "-$p" 2>/dev/null; done
    for _ in $(seq 20); do
        alive=0
        for p in "${pids[@]}"; do kill -0 -- "-$p" 2>/dev/null && alive=1; done
        [ "$alive" = 0 ] && break
        sleep 0.25
    done
    for p in "${pids[@]}"; do kill -KILL -- "-$p" 2>/dev/null; done
    echo "gz processes after: $(pgrep -fc "$GZ_PROC")"
}
trap cleanup EXIT
trap 'exit 130' INT TERM

setsid ros2 run ros_gz_bridge parameter_bridge --ros-args -p config_file:="$SIM_DIR/config/bridge.yaml" >"$LOG/bridge.log" 2>&1 &
pids+=($!)
client=""
if [ $# -gt 0 ]; then
    setsid "$@" >"$LOG/client.log" 2>&1 &
    client=$!
    pids+=("$client")
fi
sleep 2

setsid gz sim -s -r -v 2 -z "$STEP_HZ" --iterations "$SIM_MS" "$SIM_DIR/worlds/ego_scenario.sdf" >"$LOG/gz.log" 2>&1 &
gz=$!
pids+=("$gz")
echo "gz pid $gz, process group $(ps -o pgid= -p "$gz" | tr -d ' '), $SIM_MS steps of 1 ms"

sleep 2
echo "gz processes during: $(pgrep -fc "$GZ_PROC")"
timeout 10 gz topic -l >"$LOG/gz_topics.txt" 2>&1
timeout 10 ros2 topic list >"$LOG/ros_topics.txt" 2>&1

wait_for() {  # pid name
    for _ in $(seq $((WALL_LIMIT * 2))); do
        kill -0 "$1" 2>/dev/null || { wait "$1"; echo "$2 exit code $?"; return; }
        sleep 0.5
    done
    echo "$2 still running after ${WALL_LIMIT}s, stopping it" >&2
}
wait_for "$gz" gz
[ -n "$client" ] && WALL_LIMIT=20 && wait_for "$client" client

# Phase 2 Notes: Workload from a Gazebo Simulation

## Scenario
- `sim/worlds/ego_scenario.sdf`, headless Gazebo: a flat straight road, an Ackermann ego car, a lead car and two static obstacles (400 m and 700 m, beside the lane). Primitive shapes only.
- Speeds and two lane shifts are scripted in `sim/drive_profile.py`. 60 s are recorded, after a 5 s standstill that is not.

## Signals (`config/signals_ego.yaml`)
- 36 signals, one per 11-bit CAN ID: 11 at 10 ms, 13 at 50 ms, 12 at 100 ms. The 50 and 100 ms phases are staggered.
- 10 ms: wheel speeds, accelerations, angular rates, steering angle. 50 ms: ego pose and velocity, lead and obstacle range and bearing.
- 100 ms: odometer, engine rpm, headway, time to collision, driver targets, curvature, nearest object, and 4 synthetic signals.
- `source` says where each value comes from: `simulation`, `derived`, `command` or `synthetic`.

## Encoding and time base
- `raw = round((value - offset) / scale)` as little endian uint16 in bytes 0-1, limited to 0xFFFE; byte 2 (flags) is 0 (`include/bench/SignalCodec.hpp`).
- Timestamps are 1000 s + simulation time, rounded to microseconds, sorted by time then CAN ID.
- A sample at time T uses the latest message stamped at or before T, computed only after all inputs have passed T.
- Injected faults: no `yaw_rate` frames from 30.0 to 31.0 s; one `wheel_speed_fl` frame of 0xFFFF at 31.2 s.

## Trace
- `traces/ego_run1.candump`: 88,700 frames, 3,636,700 bytes. Committed once; recommit only if the scenario changes.
- sha256 `f02c06d22652c4eaef05487ce109dbd3d9f8701a0e4477f5b331554769d087e4`
- Repeated recordings on one machine were byte-identical. Other Gazebo versions or hardware may differ.
- `tests/data/mini_trace.candump` holds its lines with 1030.5 s <= time < 1032.0 s.

## Regenerate
```
bash -c 'source /opt/ros/lyrical/setup.bash; cmake -S sim -B sim/build && cmake --build sim/build'
sim/record_trace.sh /tmp/ego_run.candump
python3 scripts/trace_stats.py /tmp/ego_run.candump --compare traces/ego_run1.candump
```

## Replay
```
taskset -c 3 ./build/sensor_bench --mode trace_replay --trace traces/ego_run1.candump --out <csv>
```
- A tick is a 10 ms window of trace time: ingest, fusion tick at the window end (timeout 250 ms), branch tick. `--frames-per-tick N` replays fixed counts instead.
- Each channel is primed with its first trace frame. Pass k is shifted by k x 60.00 s; pipeline state carries over.
- One timed sample is one pass (6,000 windows). Time per window is pass time / 6,000, an average. Refilling the pass buffers is not timed.
- p99 needs at least 10,000 samples (the default without `--quick`). The metadata JSON records the timer overhead and trace hash.
- Branch fractions are means over the windows of an untimed replay of the first pass and of the first timed pass.

## Limitations
- Simple vehicle dynamics, scripted drivers, a flat road, no sensor noise, 36 channels.
- `accel_z`, `roll_rate` and `pitch_rate` are constant.
- The IMU reports no acceleration for velocity-controlled models, so `accel_x` and `accel_y` are derived from odometry and are smoother than real IMU data.
- `speed_target` and `yaw_rate_target` are driver commands from the profile, not sensor readings. 4 signals are synthetic.
- One signal per CAN ID. A real bus packs several per frame, so frames per tick are higher here.
- The branch kernel marks data older than 1 ms as stale, so every channel is stale on every tick. It sets the same flag bit as the fusion tick, so the 250 ms timeout has no visible effect in the flags.
- `peak_value` never decays: after the 0xFFFF frame `wheel_speed_fl` keeps taking the spike branch (on every second window), and peaks carry into later passes.
- At 36 channels, timings are not a layout result, and one window costs less than the timer can resolve. Larger channel counts (Phase 2B) are needed.

## Phase 2B: the trace replicated to larger channel counts

Everything here is **multiplexed, not simulated**: more channels are made by repeating one 36-signal recording, not by simulating more sensors.

### Trace used
- `traces/ego_clean.candump`: recorded with `sim/record_trace.sh --no-faults`, 88,800 frames, 3,640,800 bytes.
- sha256 `b62b4e70f40b3970ed28f78cd16ad320ba69e297144b1120e41c001870cd50a4`
- `traces/ego_run1.candump` (with the injected faults) appears only as the `sim_single` reference row at N = 36.

### Replication
- N = 36 x R channels, R in {1, 10, 100, 1000, 3500, 7000}. Windows are built one at a time and never stored.
- Copy k uses CAN ID `base + k * 0x800` (29-bit IDs from copy 1) and dense index `k * 36 + i`.
- Copy k is shifted in time by `perm[k mod 6000]` windows, where `perm` is a seeded permutation of the window indices with `perm[0] = 0`. At R = 7000, 2,000 copies share their shift with another copy.

### Order inside a window
- All frames of a window share one timestamp, so no order is a time order.
- `shuffled` (seeded) is the headline result.
- `sorted_by_id` visits channels in ascending order. It is a best case sequential scan.

### Matched synthetic baseline (`synthetic_matched`)
- Same CAN IDs, periods, tick, window count and start window rule. Frames per window equal the replicated mean at the same R. Phase 1 value encoding and generator.
- The values differ, so the branch fractions differ. They are reported for both origins in every run (`br_*` columns).
- Synthetic frames are spread through the window, so a few are under 1 ms old at the tick. Trace frames never are.

### What is timed
- A tick is ingest, fusion (timeout 250 ms) and branch tick. Phase 1 used a 1 ms timeout, and its `hybrid_cycle` has no branch tick. Compare only rankings and ratios, and do not set `hybrid` here against `hybrid_cycle`.
- R = 1: one sample is one pass (6,000 windows), `hybrid` only.
- R >= 10: one sample is one window. `hybrid`, `ingest_only`, `fusion_tick_only` and `branch_heavy` are separate runs, with the other stages run untimed between samples.
- `per_window_ns` is on every row. `p50_ns`, `iqr_ns` and `p99_ns` are per sample.
- Branch fractions and access order come from an untimed replay of the timed windows (at most 6,000).
- An untimed pre-check counts lookup misses and out-of-range channel indices over one pass. The run aborts if either is not 0.

### Start windows
- Launch j (from 0) starts at window `floor(j * 6000 / launches)`, applied after the warm-up (6,000 windows for R <= 1000, otherwise 1,000).
- For R >= 3500 the 5 launches take 1,200 samples each, so together they cover all 6,000 windows.

### Run tiers
| R | N | launches x samples | rows | p99 | rough time |
|---|---|---|---|---|---|
| 1 | 36 | 10 x 10,000 passes | hybrid (incl. `sim_single`) | yes | 63 min |
| 10, 100 | 360, 3,600 | 10 x 10,000 | 4 stages | yes | 7 min |
| 1000 | 36,000 | 10 x 10,000 | 4 stages | yes | 80 min |
| 3500 | 126,000 | 5 x 1,200 | 4 stages | no | 25 min |
| 7000 | 252,000 | 5 x 1,200 | 4 stages | no | 55 min |

The times (about 4 h in total) are estimates from prototype window costs, not measurements with this runner.

```
python3 scripts/run_trace_scale.py          # all tiers, output in results_phase2/
```

### Limitations
- One CAN bus carries at most about 80 frames per 10 ms, so even R = 10 (148 frames per window) is more than one bus. Read larger R as aggregated or fleet traffic.
- Copies differ only by their time shift, so every copy has the same vehicle dynamics.
- The 250 ms timeout differs from Phase 1 (1 ms).

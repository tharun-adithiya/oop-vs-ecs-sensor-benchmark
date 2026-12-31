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

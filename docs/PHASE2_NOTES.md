# Phase 2 Notes: Workload from a Gazebo Simulation

## Trace
- `traces/ego_run1.candump`: 88,700 frames, 36 signals, 60 s, 3,636,700 bytes.
- sha256 `f02c06d22652c4eaef05487ce109dbd3d9f8701a0e4477f5b331554769d087e4`
- Two recordings on this machine were byte-identical (`sha256sum`). Other versions of Gazebo or other hardware may differ.
- The file is committed once. Do not recommit a regenerated trace unless the scenario changes.

## Regenerate
```
bash -c 'source /opt/ros/lyrical/setup.bash; cmake -S sim -B sim/build && cmake --build sim/build'
sim/record_trace.sh /tmp/ego_run.candump
python3 tests/test_trace_file.py /tmp/ego_run.candump
python3 scripts/trace_stats.py /tmp/ego_run.candump --compare traces/ego_run1.candump
```
Logs go to `/tmp/slb_sim`. The benchmark build does not use ROS and does not include `sim/`.

## Signals and time base
- `config/signals_ego.yaml` lists every signal with its CAN ID, period, phase, scale, offset, valid range and source.
- The trace covers the 60 s scenario, not the 5 s standstill before it. Timestamps are 1000 s + scenario time, from simulation time stamps, rounded to microseconds, sorted by time then CAN ID.
- A sample at time T uses the latest message stamped at or before T. It is computed only after the clock and every input stream have passed T, so message arrival order has no effect. The recorder writes nothing if an input message is missing.
- `speed_target` and `yaw_rate_target` are evaluated from `sim/drive_profile.py`, the function the driver publishes, because the command topic carries no time stamp.
- Injected faults, added by the recorder: `yaw_rate` has no frames from 30.0 to 31.0 s, and `wheel_speed_fl` has one 0xFFFF frame at 31.2 s. If the trace is replicated to more channels, only the first copy keeps the faults.

## Limitations
- The IMU reports no acceleration for velocity-controlled models, so `accel_x` and `accel_y` are derived from odometry and are smoother than real IMU data.
- On a flat road without suspension, `accel_z`, `roll_rate` and `pitch_rate` stay constant for the whole trace.
- Sensors have no noise, and both drivers are scripted.
- One signal per CAN ID. A real bus packs several signals into a frame, so frames per tick are higher here than on a real bus with the same signals.

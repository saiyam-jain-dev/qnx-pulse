# Find the next process to inspect after a missed heartbeat

A watchdog can tell you when a worker went quiet. A QNX thread sample can help you decide which process to inspect next. This exercise takes about five minutes and uses synthetic data. You can repeat it with a capture from your own QNX 8.0 target.

## Run the host inspector

Clone [QNX-Pulse](https://github.com/saiyam-jain-dev/qnx-pulse). From the repository root, run the following with Python 3.10 or later.

```sh
python host/server.py --mode demo
```

Open http://127.0.0.1:8765. Watch the heartbeat counters for a few seconds. Choose **Deadlock** on the lidar worker. The simulator suppresses its heartbeats while the other workers keep reporting.

## Read a missed deadline

Wait for the 1,200 ms window to expire. The missed deadline counter should increase by one and stay there while the same fault remains active. Click **Load example**, then **Analyze threads**.

In the sample, process 4102 has a thread in REPLY. The blocked field points to process 6200. The next command to try on a target with those IDs would be `pidin -p 6200 threads`. One sample shows where the thread was waiting at that instant. Repeat the capture to see whether the wait persists.

Click **Save analysis** before clicking **Recover**. Wait for the worker's next heartbeat, then use **Export JSON**. Compare the worker state and recovery count in the two files. The saved report preserves the earlier state.

## Use your own sample

For a real incident, pair the telemetry snapshot with a sample from the same target and time window. Capture these fields on QNX 8.0.

```sh
pidin -F '%a %b %J %B' > threads.txt
```

Transfer the file to your host. Paste it into the inspector while connected to the relevant target, or use the two files offline.

```sh
python host/pidin.py qnx-pulse-bundle.json threads.txt
```

Check the unmatched list first. Process IDs can be reused. Several workers can also share a process, so a process match alone cannot identify a particular worker thread. See the [QNX pidin reference](https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.utilities/topic/p/pidin.html).

## Test the bridge or build for QNX

With GCC and Make on Linux or WSL, run `bash target/tests/run_e2e.sh`. The suite starts a C service and a worker, injects three faults over TCP and checks for three recoveries. This verifies the host path.

For the native path, follow the [SDP and QEMU steps](../README.md#native-target-build). The resource manager registers `/dev/pulseguard`. A monotonic timer sends pulses to the dispatch loop for watchdog sweeps. After starting the resource manager and worker on the target, check `cat /dev/pulseguard` before connecting the host. Native compilation and execution still need verification on a QNX installation.

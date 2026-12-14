# Codelab: Building a QNX 8.0 Watchdog Resource Manager (/dev/pulseguard)

By Saiyam Jain ([`saiyam-jain-dev`](https://github.com/saiyam-jain-dev)).

This walkthrough covers how `/dev/pulseguard` runs as a QNX Neutrino 8.0 resource manager, why driving watchdog sweeps with a `CLOCK_MONOTONIC` timer pulse avoids polling busy-loops, and how to trigger and inspect a deadlock from a host browser.

## What You Need

You need QNX SDP 8.0 (`~/qnx800/qnxsdp-env.sh`) with a QEMU `x86_64` QNX target (or an `aarch64le` board such as Raspberry Pi 5), Python 3.10+ on your host, and this repository cloned locally.

## Step 1: How `/dev/pulseguard` Fits Into QNX

A QNX resource manager handles filesystem calls like `open`, `read`, `write`, and `devctl` from user space over microkernel message passing. Inside the `#ifdef __QNXNTO__` section of [target/src/pulseguard_resmgr.c](../target/src/pulseguard_resmgr.c), I create a dispatch context, override the read, write, and devctl callbacks, and attach `/dev/pulseguard` to the pathname tree. Once running, `cat /dev/pulseguard` prints a live status table and `echo "RECOVER nav_planner" > /dev/pulseguard` sends a control command directly from the QNX shell.

## Step 2: Driving Sweeps Without Busy-Waiting

Instead of spinning a sleep thread inside the QNX build, the daemon attaches a periodic pulse handler driven by `CLOCK_MONOTONIC`:

```c
int pulse_code = pulse_attach(dpp, MSG_FLAG_ALLOC_PULSE, 0, pg_pulse_tick, &g_qnx_ctx);
int coid = message_connect(dpp, MSG_FLAG_SIDE_CHANNEL);
struct sigevent ev;
SIGEV_PULSE_INIT(&ev, coid, SIGEV_PULSE_PRIO_INHERIT, pulse_code, 0);

timer_t timer_id;
timer_create(CLOCK_MONOTONIC, &ev, &timer_id);
```

Using `CLOCK_MONOTONIC` keeps watchdog windows safe from wall-clock jumps, while `SIGEV_PULSE_INIT` feeds timer ticks straight into the `dispatch_block()` loop.

## Step 3: Cross-Compile for QNX 8.0

Source the SDP 8.0 script and compile with `qcc`:

```bash
source ~/qnx800/qnxsdp-env.sh
make -C target target-qnx ARCH=x86_64
```

You will find `pulseguard_resmgr` and `worker_sim` under `target/build/qnx-x86_64/`.

## Step 4: Boot on QEMU and Check the Device Node

Copy both binaries into QEMU with port `17700` forwarded to your host and run them:

```sh
./pulseguard_resmgr --port 17700 --tick-ms 250 &
./worker_sim --port 17700 &
cat /dev/pulseguard
```

All four workers (`nav_planner`, `lidar_ingest`, `can_gateway`, `telemetry_tx`) should show `HEALTHY` states with rising beat counts.

## Step 5: Trigger and Recover a Deadlock from the Host

Start the Python inspector on your workstation:

```bash
python host/server.py --mode live --target-host 127.0.0.1 --target-port 17700
```

Open `http://127.0.0.1:8765` and click **Deadlock** on `lidar_ingest`. The resource manager holds back fresh beats for that worker so you see it hit `WARN` at 70% of its `1200 ms` budget and then `EXPIRED`. The advisor panel flags `IPC_REPLY_BLOCK_DEADLOCK` along with `pidin` checks to inspect blocked threads. Click **Recover** (or write `RECOVER lidar_ingest` to `/dev/pulseguard`) to clear the fault and confirm recovery counters tick up.

## Step 6: Run the Local E2E Suite

If you do not have QEMU booted at the moment, you can still compile the POSIX host build and run all automated C and Python tests in one pass:

```bash
bash target/tests/run_e2e.sh
```

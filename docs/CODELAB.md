# Codelab: Building and Testing a QNX 8.0 Watchdog Resource Manager (/dev/pulseguard)

In this hands-on codelab, I walk through how `/dev/pulseguard` works on QNX Neutrino RTOS 8.0, how a timer pulse monitors worker heartbeats without polling busy-loops, and how to connect the host inspector to trigger and debug faults safely.

## Prerequisites

- QNX SDP 8.0 installed (`~/qnx800/qnxsdp-env.sh`) with a QEMU `x86_64` QNX target (or an `aarch64le` board such as Raspberry Pi 5)
- Python 3.10+ on your host workstation
- Source repository: `qnx-pulse`

## Step 1: Understand the Resource Manager Structure

Open [target/src/pulseguard_resmgr.c](../target/src/pulseguard_resmgr.c) and inspect `main()` inside the `#ifdef __QNXNTO__` section. A QNX resource manager handles filesystem operations (`open`, `read`, `write`, `devctl`) as user-space message-passing callbacks:

1. `dispatch_create()` allocates the QNX dispatch handle that multiplexes both path messages and pulses.
2. `iofunc_func_init()` fills default POSIX I/O handlers, which I override with `pg_io_read`, `pg_io_write`, and `pg_io_devctl`.
3. `resmgr_attach()` registers `/dev/pulseguard` so any QNX process can inspect status using standard `cat /dev/pulseguard` or send commands with shell redirection (`echo "RECOVER nav_planner" > /dev/pulseguard`).

## Step 2: Drive Watchdog Sweeps with a CLOCK_MONOTONIC Pulse

Instead of busy-waiting or sleeping in a separate polling thread inside the QNX path, I attach a lightweight microkernel pulse handler:

```c
int pulse_code = pulse_attach(dpp, MSG_FLAG_ALLOC_PULSE, 0, pg_pulse_tick, &g_qnx_ctx);
int coid = message_connect(dpp, MSG_FLAG_SIDE_CHANNEL);
struct sigevent ev;
SIGEV_PULSE_INIT(&ev, coid, SIGEV_PULSE_PRIO_INHERIT, pulse_code, 0);

timer_t timer_id;
timer_create(CLOCK_MONOTONIC, &ev, &timer_id);
```

Using `CLOCK_MONOTONIC` protects watchdog timeouts against wall-clock NTP jumps, while `SIGEV_PULSE_INIT` delivers non-blocking ticks straight into the `dispatch_block()` event loop.

## Step 3: Cross-Compile for QNX 8.0 with `qcc`

Load the QNX SDP 8.0 environment and compile both binaries for `x86_64`:

```bash
source ~/qnx800/qnxsdp-env.sh
make -C target target-qnx ARCH=x86_64
```

This builds `target/build/qnx-x86_64/pulseguard_resmgr` and `target/build/qnx-x86_64/worker_sim`.

## Step 4: Run Inside QEMU and Verify `/dev/pulseguard`

Transfer both binaries into QEMU (making sure port `17700` is forwarded to the host) and start them inside the QNX shell:

```sh
./pulseguard_resmgr --port 17700 --tick-ms 250 &
./worker_sim --port 17700 &
cat /dev/pulseguard
```

You should see four registered subsystems (`nav_planner`, `lidar_ingest`, `can_gateway`, and `telemetry_tx`) printing `HEALTHY` states and incrementing heartbeat counters.

## Step 5: Connect the Host Inspector and Inject a Deadlock

On your host workstation, start the Python inspector against the forwarded TCP port:

```bash
python host/server.py --mode live --target-host 127.0.0.1 --target-port 17700
```

Open `http://127.0.0.1:8765`, pick `lidar_ingest`, and click **Deadlock**:

1. The resource manager suppresses `lidar_ingest` beats while keeping the watchdog clock running.
2. At `70%` of its timeout window, the state badge shifts to `WARN`.
3. Once `1200 ms` elapses, `/dev/pulseguard` records a missed deadline, transitions the worker to `EXPIRED`, and updates the **Deterministic Root-Cause Advisor** with `IPC_REPLY_BLOCK_DEADLOCK` diagnostic checks (`pidin -p <pid> threads` and `pidin -F '%a %b %N %h %p' | grep REPLY`).
4. Click **Recover** (or run `echo "RECOVER lidar_ingest" > /dev/pulseguard` on QNX) to clear the fault and verify `recovery_count` increments cleanly.

## Step 6: Run the Local Automated Test Suite

When working without a live QNX board attached, run the POSIX simulation build and full integration tests:

```bash
bash target/tests/run_e2e.sh
```

This compiles the C resource manager core with `-Wall -Wextra -Werror`, runs all 4 C state-machine unit tests, exercises a live TCP round-trip (`REGISTER -> BEAT -> FAULT -> EXPIRED -> RECOVER`), and validates all host HTTP endpoints.

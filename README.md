# QNX-Pulse

QNX-Pulse is a `/dev/pulseguard` watchdog resource manager and browser inspector for **QNX Neutrino RTOS 8.0**. I built it for the QNX Global Hackathon (`Developer Tooling & Host Tools`) so you can watch subsystem heartbeats, inject stalls or deadlocks from your laptop, and test recovery without modifying application binaries every time.

By Saiyam Jain ([`saiyam-jain-dev`](https://github.com/saiyam-jain-dev)).

## Why I Built It

When debugging multi-process QNX services inside QEMU or on a dev board, finding out *which* worker stalled usually means flipping between `pidin` terminals and guessing whether a process blocked on a reply, got starved of CPU time, or simply hung. Putting the watchdog under `/dev/pulseguard` solves both sides: QNX processes can read status right from `cat /dev/pulseguard`, while the host web inspector connects over TCP so you can trip faults, inspect what went wrong, and force recovery in one click.

## How It Runs on QNX 8.0

The target binary targets **QNX SDP 8.0** (`x86_64` for QEMU and `aarch64le` for boards like Raspberry Pi 5) using `qcc` and GNU `make`.

In [target/src/pulseguard_resmgr.c](target/src/pulseguard_resmgr.c), the `#ifdef __QNXNTO__` path registers `/dev/pulseguard` in the QNX pathname space using the standard dispatch loop (`resmgr_attach`, read/write/devctl handlers) and schedules periodic sweeps with a `CLOCK_MONOTONIC` timer pulse (`SIGEV_PULSE_INIT` + `timer_create`). When building on Linux or WSL for automated tests, the same core state machine in [target/src/pulseguard_core.c](target/src/pulseguard_core.c) and TCP bridge in [target/src/telemetry_bridge.c](target/src/telemetry_bridge.c) run inside a portable POSIX loop so the protocol and watchdog transitions still get exercised on every CI push.

```text
QNX 8.0 Target (QEMU x86_64 / RPi 5)               Host Workstation
+------------------------------------+             +------------------------------------+
| /dev/pulseguard (pulseguard_resmgr)|<-- TCP ---->| host/server.py (HTTP + SSE UI)     |
|  - QNX dispatch + timer pulse      |   17700     |  - Live worker window progress     |
|  - POSIX test fallback on Linux    |             |  - Stall / Deadlock / Recover      |
+-----------------^------------------+             |  - Root-cause checks + JSON export |
                  | /dev/pulseguard or TCP         +------------------------------------+
+-----------------+------------------+
| Sample workers (worker_sim)        |
|  nav_planner, lidar_ingest, ...    |
+------------------------------------+
```

See [docs/SDLC_DESIGN.md](docs/SDLC_DESIGN.md) for the design trade-offs, state rules, and concurrency fixes made during testing.

## Quick Start on QNX 8.0 (QEMU x86_64)

Load QNX SDP 8.0 and compile the target binaries:

```bash
source ~/qnx800/qnxsdp-env.sh
make -C target target-qnx ARCH=x86_64
```

Use `ARCH=aarch64le` if you are deploying to a Raspberry Pi 5. Copy `target/build/qnx-x86_64/pulseguard_resmgr` and `worker_sim` into QEMU with port `17700` forwarded to your host, then launch them:

```sh
./pulseguard_resmgr --port 17700 --tick-ms 250 &
./worker_sim --port 17700 &
cat /dev/pulseguard
```

Start the host inspector on your workstation (Python 3.10+, standard library only):

```bash
python host/server.py --mode live --target-host 127.0.0.1 --target-port 17700
```

Open `http://127.0.0.1:8765`. If you do not have QEMU booted yet, launch with `--mode demo` to try the UI against the built-in host simulator.

## Watchdog States & Fault Injection

Each worker beats inside its configured `timeout_ms` budget. At 70% of the budget without a heartbeat, its state moves to `WARN`. Once `timeout_ms` runs out, it becomes `EXPIRED` and counts a single missed deadline for that outage window instead of spamming duplicate increments on later sweeps.

Triggering `STALL`, `DEADLOCK`, or `CPU_STARVE` suppresses stale beats inside the daemon so you can observe the full `HEALTHY -> WARN -> EXPIRED` transition on demand and verify `RECOVER <worker>` restores clean operation. On the host, [host/diagnostics.py](host/diagnostics.py) maps each fault state to relevant `pidin` checks.

## Codelab & Tests

I wrote a walkthrough for the **Best Codelab / Tutorial** track in [docs/CODELAB.md](docs/CODELAB.md).

To compile the host simulation binary and run the full C unit + live TCP integration + Python HTTP test suite locally:

```bash
bash target/tests/run_e2e.sh
```

## License

MIT ([LICENSE](LICENSE))

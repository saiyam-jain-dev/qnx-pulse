# QNX-Pulse

QNX-Pulse is a deterministic watchdog resource manager (`/dev/pulseguard`) and host developer inspector built for **QNX Neutrino RTOS 8.0**. I built it for the **Developer Tooling & Host Tools** category so embedded engineers running QNX on QEMU or hardware targets can monitor worker heartbeats, inject real-time stalls or IPC deadlocks, inspect root-cause suggestions, and test recovery paths from their host workstation.

## QNX Environment and Toolchain

- **QNX Version:** QNX Software Development Platform (SDP) 8.0 / QNX Neutrino RTOS 8.0
- **Primary Target:** QEMU `x86_64` QNX 8.0 virtual target (portable to `aarch64le` targets such as Raspberry Pi 5)
- **Toolchain:** `qcc` (`-Vgcc_ntox86_64` or `-Vgcc_ntoaarch64le`) using GNU `make`
- **Host Inspector Runtime:** Python 3.10+ (standard library only, no third-party pip packages required)

## Evidence of QNX Use

The target daemon in [target/src/pulseguard_resmgr.c](target/src/pulseguard_resmgr.c) uses native QNX Neutrino 8.0 resource manager and microkernel primitives inside `#ifdef __QNXNTO__`:

1. **Resource Manager Attachment:** `dispatch_create()`, `iofunc_func_init()`, `iofunc_attr_init()`, and `resmgr_attach()` register `/dev/pulseguard` in the QNX pathname space so local processes can read telemetry with `cat /dev/pulseguard` and issue control commands with `open()`/`write()` or `devctl()`.
2. **Custom `io_read`, `io_write`, and `io_devctl` Handlers:** `pg_io_read()` replies via `MsgReplyv()` with formatted worker state tables, `pg_io_write()` reads commands via `resmgr_msgread()`, and `pg_io_devctl()` serves `DCMD_PULSEGUARD_STATUS` and `DCMD_PULSEGUARD_RESET` (defined in [target/include/pulseguard_protocol.h](target/include/pulseguard_protocol.h) with `__DIOF` / `__DION`).
3. **Timer Pulse Sweep:** `pulse_attach()`, `message_connect(dpp, MSG_FLAG_SIDE_CHANNEL)`, `SIGEV_PULSE_INIT()`, and `timer_create(CLOCK_MONOTONIC, ...)` schedule a periodic kernel pulse that calls `pg_registry_sweep()` to move workers cleanly through `INIT`, `HEALTHY`, `WARN`, and `EXPIRED` states.
4. **Hardware I/O Privilege Check:** `ThreadCtl(_NTO_TCTL_IO, 0)` runs during initialization on QNX targets.
5. **Dual-Mode Portability:** A non-QNX POSIX simulation loop (`#else`) wraps the exact same C state machine ([target/src/pulseguard_core.c](target/src/pulseguard_core.c)) and TCP telemetry bridge ([target/src/telemetry_bridge.c](target/src/telemetry_bridge.c)) so the host test suite can verify protocol, state transitions, and socket framing on Linux or WSL without stubbing out application logic.

## Architecture

```text
QNX 8.0 Target (QEMU x86_64 / RPi 5)               Host Workstation (Windows / macOS / Linux)
+------------------------------------+             +------------------------------------------+
| /dev/pulseguard (pulseguard_resmgr)|<-- TCP ---->| host/server.py (HTTP + SSE Inspector)    |
|  - dispatch + resmgr_attach        |   17700     |  - Live worker state & timeout progress  |
|  - CLOCK_MONOTONIC timer pulse     |             |  - Fault buttons: STALL / DEADLOCK / STARVE|
|  - io_read / io_write / io_devctl  |             |  - Deterministic QNX root-cause advisor  |
+-----------------^------------------+             |  - JSON bundle export & raw CLI view     |
                  | open/write /dev/pulseguard     +------------------------------------------+
+-----------------+------------------+
| Worker Subsystems (worker_sim)     |
|  nav_planner, lidar_ingest, ...    |
+------------------------------------+
```

## Quick Start on QNX 8.0 (QEMU x86_64)

1. Source your QNX SDP 8.0 environment on your build host:

```bash
source ~/qnx800/qnxsdp-env.sh
```

2. Cross-compile the QNX binaries:

```bash
make -C target target-qnx ARCH=x86_64
```

For Raspberry Pi 5 (`aarch64le`), pass `ARCH=aarch64le`:

```bash
make -C target target-qnx ARCH=aarch64le
```

3. Copy `target/build/qnx-x86_64/pulseguard_resmgr` and `worker_sim` to your running QNX 8.0 QEMU target (with host port forwarding on `17700:17700`) and launch both:

```sh
./pulseguard_resmgr --port 17700 --tick-ms 250 &
./worker_sim --port 17700 &
cat /dev/pulseguard
```

4. Launch the Host Developer Inspector on your workstation:

```bash
python host/server.py --mode live --target-host 127.0.0.1 --target-port 17700
```

Open `http://127.0.0.1:8765` in your browser. If you do not have a QEMU target running yet, start in offline demo mode instead:

```bash
python host/server.py --mode demo
```

## Fault Injection and Root-Cause Checks

Each monitored subsystem reports periodic heartbeats within its configured `timeout_ms` window:

- At `70%` of `timeout_ms` without a heartbeat, the watchdog transitions the worker to `WARN` so the UI highlights shrinking margin before expiry.
- At `100%` of `timeout_ms`, the watchdog marks the worker `EXPIRED` and increments `missed_deadlines` once per outage window.
- Injecting `STALL`, `DEADLOCK`, or `CPU_STARVE` suppresses stale heartbeats at the resource manager level so the expiry path and operator recovery pulse (`RECOVER <worker>`) can be exercised repeatably.
- On the host, [host/diagnostics.py](host/diagnostics.py) pairs every expired or warned worker with QNX troubleshooting commands such as `pidin -p <pid> threads` and `pidin sched`.

## Codelab and Verification

- Step-by-step tutorial: [docs/CODELAB.md](docs/CODELAB.md)
- Verification tests cover the C watchdog state machine, protocol parser, fault-injection suppression, recovery counters, and host HTTP/SSE inspector:

```bash
make -C target host-sim test
python host/tests/test_host.py -v
bash target/tests/run_e2e.sh
```

## License

This project is released under the MIT License in [LICENSE](LICENSE).

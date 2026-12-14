# QNX-Pulse SDLC & Architecture Notes

By Saiyam Jain ([`saiyam-jain-dev`](https://github.com/saiyam-jain-dev)).

## Problem Scope

Watchdogs in embedded QNX nodes are easy to write poorly. Common mistakes include sleeping against `CLOCK_REALTIME` (which jumps on NTP updates), incrementing missed-deadline counters on every sweep while a worker stays down, or coupling host telemetry so tightly to QNX IPC that you cannot unit-test the state machine in CI without booting QEMU.

## Core Design Decisions

### Keeping State Logic Separate From QNX Dispatch Glue

Worker registration, timeout math, fault suppression, and ring-buffer events live inside `pulseguard_core.c` with no direct QNX dependency. That lets the exact same C logic compile under `qcc` on QNX 8.0 and under `gcc -Wall -Wextra -Werror` on Linux CI.

### Early Warning Threshold Before Expiry

A worker shifts to `WARN` once 70% of its `timeout_ms` budget passes without a heartbeat. Operators see scheduling pressure or slow loops before a hard timeout trips.

### Edge-Triggered Miss Counting

Crossings into `EXPIRED` increment `missed_deadlines` once per outage window rather than on every subsequent watchdog tick. A recovery command clears the injection. Only an accepted heartbeat restores `HEALTHY` and increments the recovery counter after expiry. Resetting counters preserves the last heartbeat, active fault and state.

### Monotonic Timing and Multiplexed TCP Bridge

All deadline math uses `CLOCK_MONOTONIC`. During initial end-to-end testing, a single-connection accept loop inside `telemetry_bridge.c` stalled inspector queries whenever `worker_sim` kept a socket open. Switching the bridge thread to a 32-slot `select()` loop resolved concurrent worker and inspector connections without spawning extra threads.

### Zero-Dependency Host Tooling

Using Python's standard library HTTP server, Server-Sent Events, and plain HTML/CSS/JS keeps host setup down to one command (`python host/server.py`) with nothing extra to install.

## Test Scope

The C suite checks registration, 70%/100% threshold transitions, single-count miss gating, fault suppression, JSON escaping, and counter resets. The live bash harness boots both binaries, sends real TCP beats, runs `STALL`, `DEADLOCK` and `CPU_STARVE` in sequence, waits for expiry and checks the next accepted heartbeat before running the host HTTP unit suite.

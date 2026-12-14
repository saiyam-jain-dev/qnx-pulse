#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$ROOT_DIR"

make -C target host-sim
PORT="${PG_PORT:-17700}"

./target/build/host/pulseguard_resmgr --port "$PORT" --tick-ms 250 &
MGR_PID=$!
cleanup() {
  kill "${WRK_PID:-}" "$MGR_PID" 2>/dev/null || true
  wait "${WRK_PID:-}" "$MGR_PID" 2>/dev/null || true
}
trap cleanup EXIT

sleep 0.3
kill -0 "$MGR_PID"
./target/build/host/worker_sim --port "$PORT" --tcp &
WRK_PID=$!
wait "$WRK_PID"

#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$ROOT_DIR"

make -C target host-sim test
PORT="${PG_TEST_PORT:-17799}"

./target/build/host/pulseguard_resmgr --port "$PORT" --tick-ms 100 &
MGR_PID=$!
cleanup() {
  kill "${WRK_PID:-}" "${MGR_PID:-}" 2>/dev/null || true
  wait "${WRK_PID:-}" "${MGR_PID:-}" 2>/dev/null || true
}
trap cleanup EXIT

sleep 0.3
kill -0 "$MGR_PID"
./target/build/host/worker_sim --port "$PORT" --tcp &
WRK_PID=$!
sleep 0.6

kill -0 "$WRK_PID"
python3 host/tests/e2e_bridge_check.py --port "$PORT"
python3 host/tests/test_host.py -v

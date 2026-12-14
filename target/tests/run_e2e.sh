#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$ROOT_DIR"

make -C target host-sim test
PORT=17799

./target/build/host/pulseguard_resmgr --port "$PORT" --tick-ms 100 >/tmp/pg_mgr.log 2>&1 &
MGR_PID=$!
cleanup() {
  kill "${WRK_PID:-}" "${MGR_PID:-}" 2>/dev/null || true
  wait "${WRK_PID:-}" "${MGR_PID:-}" 2>/dev/null || true
}
trap cleanup EXIT

sleep 0.3
./target/build/host/worker_sim --port "$PORT" --tcp --duration 6 >/tmp/pg_wrk.log 2>&1 &
WRK_PID=$!
sleep 0.6

python3 host/tests/e2e_bridge_check.py --port "$PORT"
python3 host/tests/test_host.py -v

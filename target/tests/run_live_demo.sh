#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$ROOT_DIR"

if [ ! -x target/build/host/pulseguard_resmgr ]; then
  make -C target host-sim
fi

./target/build/host/pulseguard_resmgr --port 17700 --tick-ms 250 >/tmp/pg_mgr_live.log 2>&1 &
MGR_PID=$!
cleanup() {
  kill "$MGR_PID" 2>/dev/null || true
}
trap cleanup EXIT

sleep 0.3
exec ./target/build/host/worker_sim --port 17700 --tcp

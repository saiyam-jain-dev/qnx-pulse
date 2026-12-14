"""Live E2E smoke test connecting TargetBridgeClient to a running pulseguard_resmgr."""

from __future__ import annotations

import argparse
import sys
import time
from pathlib import Path

HOST_DIR = Path(__file__).resolve().parents[1]
if str(HOST_DIR) not in sys.path:
    sys.path.insert(0, str(HOST_DIR))

from qnx_client import TargetBridgeClient  # noqa: E402


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=17700)
    args = parser.parse_args()

    client = TargetBridgeClient(args.host, args.port, timeout=2.0)
    if not client.ping():
        raise AssertionError("PING failed")

    initial = client.get_status()
    if initial["summary"]["active_workers"] < 4:
        raise AssertionError(f"Expected >= 4 active workers, got {initial}")

    client.inject_fault("nav_planner", "DEADLOCK")
    deadline = time.monotonic() + 2.5
    expired = False
    while time.monotonic() < deadline:
        snap = client.get_status()
        nav = next(w for w in snap["workers"] if w["name"] == "nav_planner")
        if nav["state"] == "EXPIRED":
            expired = True
            break
        time.sleep(0.15)
    if not expired:
        raise AssertionError("nav_planner did not transition to EXPIRED")

    client.recover_worker("nav_planner")
    after = client.get_status()
    nav_after = next(w for w in after["workers"] if w["name"] == "nav_planner")
    if nav_after["state"] != "HEALTHY" or nav_after["recovery_count"] < 1:
        raise AssertionError(f"Recovery failed: {nav_after}")

    print(
        f"LIVE_E2E_OK beats={after['summary']['total_beats']} "
        f"missed={after['summary']['total_missed_deadlines']} "
        f"recoveries={after['summary']['total_recoveries']}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

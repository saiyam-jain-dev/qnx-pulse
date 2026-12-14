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

    def wait_for(expected: str) -> dict:
        deadline = time.monotonic() + 4
        while time.monotonic() < deadline:
            snapshot = client.get_status()
            if any(w["name"] == "nav_planner" and w["state"] == expected for w in snapshot["workers"]):
                return snapshot
            time.sleep(0.05)
        raise AssertionError(f"nav_planner did not reach {expected}")

    for mode in ("STALL", "DEADLOCK", "CPU_STARVE"):
        before = wait_for("HEALTHY")["summary"]
        client.inject_fault("nav_planner", mode)
        try:
            expired = wait_for("EXPIRED")
            if expired["summary"]["total_missed_deadlines"] != before["total_missed_deadlines"] + 1:
                raise AssertionError(f"Miss counter mismatch under {mode}")
            if not any(e["worker"] == "nav_planner" and e["to"] == "WARN" for e in expired["events"]):
                raise AssertionError(f"No warning before expiry under {mode}")
        finally:
            client.recover_worker("nav_planner")
        after = wait_for("HEALTHY")
        if after["summary"]["total_recoveries"] != before["total_recoveries"] + 1:
            raise AssertionError(f"Recovery counter mismatch under {mode}")

    print(
        f"LIVE_E2E_OK beats={after['summary']['total_beats']} "
        f"missed={after['summary']['total_missed_deadlines']} "
        f"recoveries={after['summary']['total_recoveries']}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

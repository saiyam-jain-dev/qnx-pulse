"""Correlate a single QNX 8.0 pidin capture with a watchdog snapshot."""

from __future__ import annotations

import argparse
import json
import re
from pathlib import Path
from typing import Any


PIDIN_COMMAND = "pidin -F '%a %b %J %B'"
ROW = re.compile(r"(\d{1,10})\s+(\d{1,10})\s+([A-Z][A-Z_]{1,24})(?:\s+(.{1,128}))?", re.ASCII)


def analyze_threads(capture: str, snapshot: dict[str, Any]) -> dict[str, Any]:
    """Match PIDs only. A heartbeat identifies a worker, not the thread that sent it."""
    if not isinstance(capture, str) or len(capture) > 65536:
        raise ValueError("Paste one pidin capture of at most 65,536 characters.")
    workers: dict[int, list[dict[str, str]]] = {}
    for worker in snapshot["workers"]:
        pid = int(worker["pid"])
        if pid > 0:
            workers.setdefault(pid, []).append({"name": worker["name"], "state": worker["state"]})

    threads = []
    seen = set()
    by_pid: dict[int, list[dict[str, Any]]] = {}
    for line_no, line in enumerate(capture.splitlines(), 1):
        line = line.strip()
        if not line or line.lower().split() == ["pid", "tid", "state", "blocked"]:
            continue
        match = ROW.fullmatch(line)
        if not match:
            raise ValueError(f"Check line {line_no}. Use {PIDIN_COMMAND} on QNX 8.0.")
        pid, tid = map(int, match.group(1, 2))
        state, blocked = match.group(3, 4)
        if (pid, tid) in seen:
            raise ValueError(f"Repeated PID/TID on line {line_no}. Use a single capture.")
        seen.add((pid, tid))
        by_pid.setdefault(pid, []).append({"tid": tid, "state": state, "blocked": blocked})
        if pid not in workers:
            continue
        check = f"pidin -p {pid} threads"
        hint = "Compare this thread with another sample from the same outage."
        peer = None
        if state in {"SEND", "REPLY"}:
            if blocked and re.fullmatch(r"[1-9][0-9]{0,9}", blocked):
                peer = int(blocked)
                check = f"pidin -p {peer} threads"
            hint = ("Waiting for a server reply. Inspect the server threads." if state == "REPLY"
                    else "Waiting for a server to receive the message. Check its receive loop.")
        elif state == "READY":
            hint = "Ready to run. Compare priorities across repeated samples."
            check = "pidin sched"
        elif state == "MUTEX":
            hint = "Waiting for a mutex. Compare the owner and lock count across samples."
        threads.append({
            "pid": pid, "tid": tid, "state": state, "blocked": blocked, "peer_pid": peer,
            "workers": workers[pid], "hint": hint, "check": check,
        })
    if not seen:
        raise ValueError(f"No thread rows. Paste the output of {PIDIN_COMMAND}.")
    # Store each server once even if many clients are waiting for it.
    peers = {t["peer_pid"] for t in threads if t["peer_pid"] is not None}
    return {
        "server_threads": {str(pid): rows for pid, rows in by_pid.items() if pid in peers},
        "platform": snapshot["platform"],
        "uptime_ms": snapshot["summary"]["uptime_ms"],
        "rows": len(seen),
        "threads": threads,
        "unmatched_pids": sorted(workers.keys() - {t["pid"] for t in threads}),
    }


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("bundle", type=Path, help="JSON exported by the inspector")
    parser.add_argument("capture", type=Path, help=f"Output from {PIDIN_COMMAND}")
    args = parser.parse_args()
    try:
        data = json.loads(args.bundle.read_text(encoding="utf-8-sig"))
        report = analyze_threads(args.capture.read_text(encoding="utf-8-sig"), data["snapshot"])
    except (KeyError, TypeError, OSError, ValueError) as exc:
        parser.error(f"Check the bundle and pidin capture. {exc}")
    print(json.dumps(report, indent=2))

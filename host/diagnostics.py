"""Deterministic diagnostic analyzer for /dev/pulseguard watchdog snapshots."""

from __future__ import annotations

from typing import Any


def analyze_snapshot(snapshot: dict[str, Any]) -> dict[str, Any]:
    """Classify watchdog states into actionable QNX debugging recommendations."""
    workers = snapshot.get("workers", [])
    summary = snapshot.get("summary", {})
    findings: list[dict[str, Any]] = []

    if not workers:
        disconnected = snapshot.get("platform") == "disconnected"
        return {
            "overall_status": "disconnected" if disconnected else "waiting",
            "finding_count": 1,
            "findings": [{
                "worker": "system",
                "severity": "critical" if disconnected else "warning",
                "classification": "BRIDGE_OFFLINE" if disconnected else "NO_WORKERS",
                "summary": ("Check the bridge address and port forwarding." if disconnected
                            else "Waiting for a worker to register with the watchdog."),
                "qnx_checks": ["cat /dev/pulseguard"],
            }],
        }

    for w in workers:
        name = str(w.get("name", "unknown"))
        state = str(w.get("state", "UNKNOWN"))
        fault = str(w.get("fault", "NONE"))
        prio = int(w.get("priority", 0))
        pid = int(w.get("pid", 0))
        timeout_ms = max(1, int(w.get("timeout_ms", 1000)))
        age_ms = int(w.get("age_ms", 0))
        ratio = round(age_ms / timeout_ms, 2)

        if state == "EXPIRED" and fault == "DEADLOCK":
            findings.append(
                {
                    "worker": name,
                    "severity": "critical",
                    "classification": "IPC_REPLY_BLOCK_DEADLOCK",
                    "summary": f"{name} (PID {pid}, priority {prio}) missed its {timeout_ms} ms deadline under DEADLOCK injection.",
                    "qnx_checks": [
                        f"pidin -p {pid} threads",
                        "pidin -F '%a %b %J %B'",
                        f"echo 'RECOVER {name}' > /dev/pulseguard",
                    ],
                }
            )
        elif state == "EXPIRED" and fault == "CPU_STARVE":
            findings.append(
                {
                    "worker": name,
                    "severity": "critical",
                    "classification": "PRIORITY_STARVATION_RISK",
                    "summary": f"{name} (priority {prio}) missed its deadline under CPU_STARVE. Inspect higher-priority SCHED_FIFO loops.",
                    "qnx_checks": [
                        "pidin sched",
                        f"pidin -p {pid} threads",
                    ],
                }
            )
        elif state == "EXPIRED":
            findings.append(
                {
                    "worker": name,
                    "severity": "critical",
                    "classification": "WORKER_STALL_EXPIRED",
                    "summary": f"{name} exceeded {timeout_ms} ms without a heartbeat ({ratio}x window).",
                    "qnx_checks": [
                        "cat /dev/pulseguard",
                        f"pidin -p {pid} memory",
                        f"pidin -p {pid} timers",
                    ],
                }
            )
        elif state == "WARN":
            findings.append(
                {
                    "worker": name,
                    "severity": "warning",
                    "classification": "DEADLINE_MARGIN_LOW",
                    "summary": f"{name} is at {ratio}x of its {timeout_ms} ms watchdog window.",
                    "qnx_checks": [
                        f"pidin -p {pid} threads",
                        f"pidin -p {pid} timers",
                    ],
                }
            )

        elif state in {"INIT", "RECOVERING"} or fault != "NONE":
            findings.append({
                "worker": name,
                "severity": "warning",
                "classification": "WAITING_FOR_BEAT" if fault == "NONE" else "FAULT_ACTIVE",
                "summary": (f"{name} is waiting for a heartbeat." if fault == "NONE"
                            else f"{name} is suppressing heartbeats for the {fault} test."),
                "qnx_checks": [f"pidin -p {pid} threads"],
            })

        elif state != "HEALTHY":
            findings.append({
                "worker": name,
                "severity": "warning",
                "classification": "UNKNOWN_STATE",
                "summary": f"{name} reported an unrecognized state ({state}). Check the target snapshot.",
                "qnx_checks": ["cat /dev/pulseguard"],
            })

    overall_status = "healthy"
    if any(f["severity"] == "critical" for f in findings):
        overall_status = "degraded"
    elif findings:
        overall_status = "warning"

    if not findings:
        findings.append(
            {
                "worker": "system",
                "severity": "ok",
                "classification": "NOMINAL",
                "summary": f"All {summary.get('active_workers', len(workers))} monitored workers are beating inside their watchdog windows.",
                "qnx_checks": ["cat /dev/pulseguard", "pidin info"],
            }
        )

    return {
        "overall_status": overall_status,
        "finding_count": len(findings),
        "findings": findings,
    }


def render_cli_preview(snapshot: dict[str, Any]) -> str:
    """Format an exact terminal view matching `cat /dev/pulseguard` on QNX 8.0."""
    s = snapshot.get("summary", {})
    lines = [
        (
            f"QNX-Pulse Watchdog ({snapshot.get('device', '/dev/pulseguard')}) | "
            f"uptime={s.get('uptime_ms', 0)}ms sweeps={s.get('sweep_count', 0)} "
            f"workers={s.get('active_workers', 0)} beats={s.get('total_beats', 0)} "
            f"missed={s.get('total_missed_deadlines', 0)} recoveries={s.get('total_recoveries', 0)}"
        )
    ]
    for w in snapshot.get("workers", []):
        lines.append(
            f"  {w.get('name', ''):<16} pid={int(w.get('pid', 0)):<6} prio={int(w.get('priority', 0)):<3} "
            f"state={w.get('state', ''):<10} fault={w.get('fault', ''):<10} "
            f"age={w.get('age_ms', 0)}/{w.get('timeout_ms', 0)}ms "
            f"beats={w.get('beat_count', 0)} missed={w.get('missed_deadlines', 0)}"
        )
    return "\n".join(lines)

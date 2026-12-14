"""TCP bridge client and offline sandbox harness for QNX-Pulse."""

from __future__ import annotations

import json
import re
import socket
import threading
import time
from dataclasses import dataclass, field
from typing import Any


VALID_FAULTS = {"NONE", "STALL", "DEADLOCK", "CPU_STARVE"}


def valid_worker(worker: str) -> str:
    if not re.fullmatch(r"[A-Za-z0-9_.-]{1,31}", worker):
        raise ValueError("Use 1 to 31 letters, digits, dots, underscores or hyphens for the worker name.")
    return worker


def validate_registration(worker: str, pid: int, priority: int, timeout_ms: int) -> None:
    valid_worker(worker)
    if not 0 <= pid <= 2147483647 or not 1 <= priority <= 255 or not 1 <= timeout_ms <= 4294967295:
        raise ValueError("Check the PID, priority (1 to 255) and positive timeout in milliseconds.")


class BridgeError(RuntimeError):
    """Raised when communicating with the QNX target telemetry bridge fails."""


class TargetBridgeClient:
    """Line-delimited TCP client for the QNX-Pulse target telemetry bridge."""

    def __init__(self, host: str = "127.0.0.1", port: int = 17700, timeout: float = 2.0) -> None:
        self.host = host
        self.port = port
        self.timeout = timeout
        self._lock = threading.Lock()

    def send_command(self, line: str) -> dict[str, Any]:
        if any(c in line for c in "\n\r\0"):
            raise ValueError("Expected one bridge command.")
        payload = (line.strip() + "\n").encode("utf-8")
        with self._lock:
            try:
                with socket.create_connection((self.host, self.port), timeout=self.timeout) as sock:
                    sock.settimeout(self.timeout)
                    sock.sendall(payload)
                    chunks: list[bytes] = []
                    while True:
                        chunk = sock.recv(4096)
                        if not chunk:
                            break
                        chunks.append(chunk)
                        if len(chunks) > 256:
                            raise BridgeError("Target response exceeds the frame limit")
                        if b"\n" in chunk:
                            break
            except OSError as exc:
                raise BridgeError(f"Failed connecting to {self.host}:{self.port}: {exc}") from exc

        raw = b"".join(chunks).decode("utf-8", errors="replace").strip()
        if not raw:
            raise BridgeError("Empty response from target telemetry bridge")
        first_line = raw.splitlines()[0]
        try:
            data = json.loads(first_line)
        except json.JSONDecodeError as exc:
            raise BridgeError(f"Invalid JSON from target: {exc}") from exc
        if not isinstance(data, dict):
            raise BridgeError("Expected a JSON object from the target")
        if data.get("ok") is False:
            raise BridgeError(str(data.get("error", "target command failed")))
        return data

    def ping(self) -> bool:
        resp = self.send_command("PING")
        return bool(resp.get("pong"))

    def get_status(self) -> dict[str, Any]:
        return self.send_command("STATUS")

    def inject_fault(self, worker: str, mode: str) -> dict[str, Any]:
        clean_mode = mode.upper().strip()
        if clean_mode not in VALID_FAULTS:
            raise ValueError(f"Unsupported fault mode: {mode}")
        return self.send_command(f"FAULT {valid_worker(worker)} {clean_mode}")

    def recover_worker(self, worker: str) -> dict[str, Any]:
        return self.send_command(f"RECOVER {valid_worker(worker)}")

    def register_worker(self, worker: str, pid: int, priority: int, timeout_ms: int) -> dict[str, Any]:
        validate_registration(worker, pid, priority, timeout_ms)
        return self.send_command(f"REGISTER {worker} {pid} {priority} {timeout_ms}")

    def reset_counters(self) -> dict[str, Any]:
        return self.send_command("RESET")


@dataclass
class _SimWorker:
    name: str
    pid: int
    priority: int
    timeout_ms: int
    period_ms: int
    last_beat_ms: int
    next_beat_ms: int
    state: str = "HEALTHY"
    fault: str = "NONE"
    beat_count: int = 0
    missed_deadlines: int = 0
    recovery_count: int = 0
    note: str = "heartbeat ok"


@dataclass
class LocalSandboxEngine:
    """Deterministic host-side harness matching /dev/pulseguard state rules."""

    workers: dict[str, _SimWorker] = field(default_factory=dict)
    events: list[dict[str, Any]] = field(default_factory=list)
    start_ms: int = field(default_factory=lambda: int(time.monotonic() * 1000))
    sweep_count: int = 0
    total_beats: int = 0
    total_missed_deadlines: int = 0
    total_recoveries: int = 0
    next_seq: int = 0
    _lock: threading.Lock = field(default_factory=threading.Lock)
    _stop_ev: threading.Event = field(default_factory=threading.Event)
    _thread: threading.Thread | None = None

    def __post_init__(self) -> None:
        now = self._now_ms()
        defaults = [
            ("nav_planner", 4101, 24, 1500, 450),
            ("lidar_ingest", 4102, 22, 1200, 350),
            ("can_gateway", 4103, 18, 2000, 600),
            ("telemetry_tx", 4104, 12, 2500, 750),
        ]
        for name, pid, prio, timeout_ms, period_ms in defaults:
            self.workers[name] = _SimWorker(
                name=name,
                pid=pid,
                priority=prio,
                timeout_ms=timeout_ms,
                period_ms=period_ms,
                last_beat_ms=now,
                next_beat_ms=now,
            )
            self._append_event(now, name, "INIT", "HEALTHY", "registered in host demo harness")

    @staticmethod
    def _now_ms() -> int:
        return int(time.monotonic() * 1000)

    def start(self) -> None:
        if self._thread is not None and self._thread.is_alive():
            return
        self._stop_ev.clear()
        self._thread = threading.Thread(target=self._loop, daemon=True)
        self._thread.start()

    def stop(self) -> None:
        self._stop_ev.set()
        if self._thread is not None:
            self._thread.join(timeout=1.0)
            self._thread = None

    def _loop(self) -> None:
        while not self._stop_ev.is_set():
            self.step(self._now_ms())
            self._stop_ev.wait(0.20)

    def _append_event(self, now_ms: int, worker: str, prev: str, nxt: str, detail: str) -> None:
        self.next_seq += 1
        self.events.append(
            {
                "seq": self.next_seq,
                "ts_ms": max(0, now_ms - self.start_ms),
                "worker": worker,
                "from": prev,
                "to": nxt,
                "detail": detail,
            }
        )
        if len(self.events) > 64:
            self.events = self.events[-64:]

    def step(self, now_ms: int) -> None:
        with self._lock:
            self.sweep_count += 1
            for w in self.workers.values():
                if w.fault == "NONE" and now_ms >= w.next_beat_ms:
                    prev = w.state
                    w.last_beat_ms = now_ms
                    w.next_beat_ms = now_ms + w.period_ms
                    w.beat_count += 1
                    self.total_beats += 1
                    w.state = "HEALTHY"
                    w.note = "cycle ok"
                    if prev in {"EXPIRED", "RECOVERING"}:
                        w.recovery_count += 1
                        self.total_recoveries += 1
                        self._append_event(now_ms, w.name, prev, "HEALTHY", "heartbeat restored")
                    elif prev == "WARN":
                        self._append_event(now_ms, w.name, prev, "HEALTHY", "warn cleared")
                    continue

                elapsed = max(0, now_ms - w.last_beat_ms)
                warn_ms = max(1, (w.timeout_ms * 70) // 100)
                if elapsed >= w.timeout_ms:
                    if w.state != "EXPIRED":
                        prev = w.state
                        w.state = "EXPIRED"
                        w.missed_deadlines += 1
                        self.total_missed_deadlines += 1
                        detail = (
                            "deadline expired (fault injected)"
                            if w.fault != "NONE"
                            else "heartbeat deadline missed"
                        )
                        w.note = detail
                        self._append_event(now_ms, w.name, prev, "EXPIRED", detail)
                elif elapsed >= warn_ms and w.state in {"HEALTHY", "INIT"}:
                    prev = w.state
                    w.state = "WARN"
                    w.note = "approaching deadline"
                    self._append_event(now_ms, w.name, prev, "WARN", "approaching timeout window")

    def get_status(self) -> dict[str, Any]:
        now = self._now_ms()
        with self._lock:
            expired = sum(1 for w in self.workers.values() if w.state == "EXPIRED")
            worker_list = []
            for w in self.workers.values():
                worker_list.append(
                    {
                        "name": w.name,
                        "pid": w.pid,
                        "priority": w.priority,
                        "state": w.state,
                        "fault": w.fault,
                        "timeout_ms": w.timeout_ms,
                        "age_ms": max(0, now - w.last_beat_ms),
                        "beat_count": w.beat_count,
                        "missed_deadlines": w.missed_deadlines,
                        "recovery_count": w.recovery_count,
                        "note": w.note,
                    }
                )
            return {
                "type": "snapshot",
                "platform": "host-demo-harness",
                "device": "/dev/pulseguard (simulated)",
                "summary": {
                    "uptime_ms": max(0, now - self.start_ms),
                    "sweep_count": self.sweep_count,
                    "active_workers": len(self.workers),
                    "expired_workers": expired,
                    "total_beats": self.total_beats,
                    "total_missed_deadlines": self.total_missed_deadlines,
                    "total_recoveries": self.total_recoveries,
                },
                "workers": worker_list,
                "events": list(self.events[-16:]),
            }

    def inject_fault(self, worker: str, mode: str) -> dict[str, Any]:
        clean = mode.upper().strip()
        if clean not in VALID_FAULTS:
            raise ValueError(f"Unsupported fault mode: {mode}")
        now = self._now_ms()
        with self._lock:
            w = self.workers.get(worker)
            if w is None:
                raise KeyError(f"Unknown worker: {worker}")
            w.fault = clean
            if clean == "NONE":
                w.note = "fault cleared"
                self._append_event(now, w.name, w.state, w.state, "fault cleared")
            else:
                w.note = f"fault injected: {clean}"
                self._append_event(now, w.name, w.state, w.state, w.note)
            return {"ok": True, "action": "FAULT", "worker": worker, "fault": clean}

    def recover_worker(self, worker: str) -> dict[str, Any]:
        now = self._now_ms()
        with self._lock:
            w = self.workers.get(worker)
            if w is None:
                raise KeyError(f"Unknown worker: {worker}")
            prev = w.state
            w.fault = "NONE"
            w.note = "waiting for heartbeat"
            self._append_event(now, w.name, prev, prev, "recovery requested")
            return {"ok": True, "action": "RECOVER", "worker": worker}

    def register_worker(self, worker: str, pid: int, priority: int, timeout_ms: int) -> dict[str, Any]:
        validate_registration(worker, pid, priority, timeout_ms)
        now = self._now_ms()
        clean = worker
        period = max(250, timeout_ms // 3)
        with self._lock:
            if len(self.workers) >= 16 and clean not in self.workers:
                raise ValueError("The watchdog supports up to 16 workers.")
            self.workers[clean] = _SimWorker(
                name=clean,
                pid=pid,
                priority=priority,
                timeout_ms=timeout_ms,
                period_ms=period,
                last_beat_ms=now,
                next_beat_ms=now + period,
                state="HEALTHY",
                note="registered by operator",
            )
            self._append_event(now, clean, "INIT", "HEALTHY", "worker registered")
            return {"ok": True, "action": "REGISTER", "worker": clean}

    def reset_counters(self) -> dict[str, Any]:
        now = self._now_ms()
        with self._lock:
            self.total_beats = 0
            self.total_missed_deadlines = 0
            self.total_recoveries = 0
            for w in self.workers.values():
                w.beat_count = 0
                w.missed_deadlines = 0
                w.recovery_count = 0
            self._append_event(now, "system", "HEALTHY", "HEALTHY", "counters reset by operator")
            return {"ok": True, "action": "RESET"}

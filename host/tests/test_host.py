"""Unit and HTTP integration tests for QNX-Pulse host inspector."""

from __future__ import annotations

import json
import sys
import threading
import unittest
import urllib.request
from unittest.mock import patch
from pathlib import Path

HOST_DIR = Path(__file__).resolve().parents[1]
if str(HOST_DIR) not in sys.path:
    sys.path.insert(0, str(HOST_DIR))

from diagnostics import analyze_snapshot, render_cli_preview
from pidin import analyze_threads
from qnx_client import BridgeError, LocalSandboxEngine, TargetBridgeClient
from server import PulseHostState, create_server


class HostInspectorTests(unittest.TestCase):
    def test_sandbox_lifecycle_fault_and_recovery(self) -> None:
        engine = LocalSandboxEngine()
        base = engine._now_ms()
        engine.step(base + 10)
        snap = engine.get_status()
        self.assertEqual(snap["summary"]["active_workers"], 4)
        self.assertEqual(snap["summary"]["expired_workers"], 0)

        engine.inject_fault("lidar_ingest", "DEADLOCK")
        engine.step(base + 1600)
        snap_expired = engine.get_status()
        self.assertGreaterEqual(snap_expired["summary"]["expired_workers"], 1)

        diag = analyze_snapshot(snap_expired)
        self.assertEqual(diag["overall_status"], "degraded")
        classifications = {f["classification"] for f in diag["findings"]}
        self.assertIn("IPC_REPLY_BLOCK_DEADLOCK", classifications)

        cli = render_cli_preview(snap_expired)
        self.assertIn("lidar_ingest", cli)
        self.assertIn("EXPIRED", cli)

        engine.recover_worker("lidar_ingest")
        self.assertEqual(engine.get_status()["summary"]["expired_workers"], 1)
        engine.step(base + 1700)
        snap_recovered = engine.get_status()
        target_worker = next(w for w in snap_recovered["workers"] if w["name"] == "lidar_ingest")
        self.assertEqual(target_worker["state"], "HEALTHY")
        self.assertEqual(target_worker["recovery_count"], 1)

    def test_shared_pid_and_peer_resolution(self) -> None:
        snap = LocalSandboxEngine().get_status()
        snap["workers"][1]["pid"] = 4101
        text = "pid tid STATE Blocked\n4101 1 REPLY 8123\n4101 2 MUTEX 8123-1 #1\n999 2 READY"
        report = analyze_threads(text, snap)
        self.assertEqual(report["rows"], 3)
        self.assertEqual(len(report["threads"]), 2)
        first, second = report["threads"]
        self.assertEqual(len(first["workers"]), 2)
        self.assertEqual(first["check"], "pidin -p 8123 threads")
        self.assertEqual(second["blocked"], "8123-1 #1")
        self.assertIsNone(second["peer_pid"])
        self.assertEqual(report["unmatched_pids"], [4103, 4104])

    def test_report_shows_server_threads_even_without_a_registered_server(self) -> None:
        snapshot = LocalSandboxEngine().get_status()
        capture = "6200 2 READY\n4102 1 REPLY 6200\n6200 3 MUTEX 123-4 #1\n4101 1 SEND 9999"
        report = analyze_threads(capture, snapshot)
        self.assertEqual(len(report["threads"]), 2)
        self.assertEqual(report["server_threads"]["6200"], [
            {"tid": 2, "state": "READY", "blocked": None},
            {"tid": 3, "state": "MUTEX", "blocked": "123-4 #1"},
        ])
        self.assertNotIn("9999", report["server_threads"])

    def test_unrecognized_worker_state_cannot_report_healthy(self) -> None:
        snapshot = LocalSandboxEngine().get_status()
        snapshot["workers"][0]["state"] = "UNKNOWN"
        diagnostics = analyze_snapshot(snapshot)
        self.assertEqual(diagnostics["overall_status"], "warning")
        self.assertEqual(diagnostics["findings"][0]["classification"], "UNKNOWN_STATE")

    def test_invalid_capture(self) -> None:
        snap = LocalSandboxEngine().get_status()
        for text in ("", "broken", "1 1 READY\n1 1 REPLY 2", "x" * 65537):
            with self.assertRaises(ValueError):
                analyze_threads(text, snap)

    def test_offline_bridge_and_failed_switch(self) -> None:
        state = PulseHostState("127.0.0.1", 12345, start_mode="live")
        with patch.object(TargetBridgeClient, "ping", return_value=False):
            with self.assertRaises(BridgeError):
                state.set_mode("live", "localhost", 9876)
        with patch.object(TargetBridgeClient, "get_status", side_effect=BridgeError("offline")):
            payload = state.get_payload()
            self.assertEqual(payload["diagnostics"]["overall_status"], "disconnected")
            self.assertEqual(payload["target"]["port"], 12345)
        state.close()

    def test_invalid_registration(self) -> None:
        for engine in (LocalSandboxEngine(), TargetBridgeClient()):
            for name in ("bad\nRESET", "x" * 32, "a'b"):
                with self.assertRaises(ValueError):
                    engine.register_worker(name, 2, 10, 300)

    def test_reset_preserves_expired_worker(self) -> None:
        engine = LocalSandboxEngine()
        engine.inject_fault("nav_planner", "CPU_STARVE")
        engine.step(engine._now_ms() + 1700)
        engine.reset_counters()
        worker = engine.get_status()["workers"][0]
        self.assertEqual((worker["state"], worker["fault"]), ("EXPIRED", "CPU_STARVE"))
        self.assertEqual(worker["missed_deadlines"], 0)

    def test_http_server_endpoints(self) -> None:
        server, state = create_server(listen_host="127.0.0.1", listen_port=0, mode="demo")
        port = server.server_address[1]
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()

        try:
            with urllib.request.urlopen(f"http://127.0.0.1:{port}/api/health", timeout=2) as resp:
                health = json.loads(resp.read().decode("utf-8"))
                self.assertTrue(health["ok"])
                self.assertEqual(health["mode"], "demo")

            req = urllib.request.Request(
                f"http://127.0.0.1:{port}/api/command",
                data=json.dumps({"action": "REGISTER", "worker": "brake_ctrl", "pid": 6120, "priority": 28, "timeout_ms": 1400}).encode("utf-8"),
                headers={"Content-Type": "application/json"},
                method="POST",
            )
            with urllib.request.urlopen(req, timeout=2) as resp:
                cmd_out = json.loads(resp.read().decode("utf-8"))
                self.assertTrue(cmd_out["ok"])
                self.assertEqual(cmd_out["worker"], "brake_ctrl")

            with urllib.request.urlopen(f"http://127.0.0.1:{port}/api/snapshot", timeout=2) as resp:
                snap_payload = json.loads(resp.read().decode("utf-8"))
                names = {w["name"] for w in snap_payload["snapshot"]["workers"]}
                self.assertIn("brake_ctrl", names)

            with urllib.request.urlopen(f"http://127.0.0.1:{port}/api/export", timeout=2) as resp:
                cd = resp.headers.get("Content-Disposition", "")
                self.assertIn("qnx-pulse-bundle.json", cd)
            req = urllib.request.Request(
                f"http://127.0.0.1:{port}/api/pidin",
                data=json.dumps({"capture": "6120 1 SEND 456", "example": True}).encode(),
                headers={"Content-Type": "application/json"},
            )
            with urllib.request.urlopen(req, timeout=2) as resp:
                analysis = json.load(resp)["pidin"]
                self.assertEqual(analysis["source"], "synthetic example")
                self.assertEqual(analysis["threads"][0]["peer_pid"], 456)
        finally:
            state.close()
            server.shutdown()
            server.server_close()
            thread.join(timeout=1.5)


if __name__ == "__main__":
    unittest.main()

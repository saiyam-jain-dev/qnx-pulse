"""Unit and HTTP integration tests for QNX-Pulse host inspector."""

from __future__ import annotations

import json
import sys
import threading
import unittest
import urllib.request
from pathlib import Path

HOST_DIR = Path(__file__).resolve().parents[1]
if str(HOST_DIR) not in sys.path:
    sys.path.insert(0, str(HOST_DIR))

from diagnostics import analyze_snapshot, render_cli_preview
from qnx_client import LocalSandboxEngine
from server import create_server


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
        snap_recovered = engine.get_status()
        target_worker = next(w for w in snap_recovered["workers"] if w["name"] == "lidar_ingest")
        self.assertEqual(target_worker["state"], "HEALTHY")
        self.assertEqual(target_worker["recovery_count"], 1)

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
        finally:
            state.close()
            server.shutdown()
            server.server_close()
            thread.join(timeout=1.5)


if __name__ == "__main__":
    unittest.main()

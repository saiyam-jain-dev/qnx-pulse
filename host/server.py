"""HTTP + SSE host developer inspector for QNX-Pulse."""

from __future__ import annotations

import argparse
import json
import os
import threading
import time
import urllib.error
import urllib.request
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import Any

from diagnostics import analyze_snapshot, render_cli_preview
from pidin import analyze_threads
from qnx_client import BridgeError, LocalSandboxEngine, TargetBridgeClient


STATIC_DIR = Path(__file__).resolve().parent / "static"


class PulseHostState:
    """Thread-safe coordinator switching between live QNX bridge and demo harness."""

    def __init__(self, target_host: str, target_port: int, start_mode: str = "auto") -> None:
        self.lock = threading.Lock()
        self.target_host = target_host
        self.target_port = target_port
        self.client = TargetBridgeClient(target_host, target_port, timeout=1.5)
        self.sandbox = LocalSandboxEngine()

        if start_mode == "demo":
            self.mode = "demo"
        elif start_mode == "live":
            self.mode = "live"
        else:
            try:
                self.mode = "live" if self.client.ping() else "demo"
            except BridgeError:
                self.mode = "demo"

        if self.mode == "demo":
            self.sandbox.start()

    def close(self) -> None:
        self.sandbox.stop()

    def set_mode(self, mode: str, target_host: str | None = None, target_port: int | None = None) -> dict[str, Any]:
        clean_mode = mode.lower().strip()
        if clean_mode not in {"live", "demo"}:
            raise ValueError("mode must be 'live' or 'demo'")
        with self.lock:
            host = str(target_host).strip() if target_host is not None else self.target_host
            port = int(target_port) if target_port is not None else self.target_port
            if not host or not 1 <= port <= 65535:
                raise ValueError("Enter a host and a TCP port between 1 and 65535.")
            candidate = TargetBridgeClient(host, port, timeout=1.5)

            if clean_mode == "live":
                if not candidate.ping():
                    raise BridgeError(f"Target {host}:{port} did not respond to PING")
                self.sandbox.stop()
            else:
                self.sandbox.start()
            self.target_host, self.target_port = host, port
            self.client, self.mode = candidate, clean_mode

            return {
                "ok": True,
                "mode": self.mode,
                "target_host": self.target_host,
                "target_port": self.target_port,
            }

    def get_payload(self) -> dict[str, Any]:
        with self.lock:
            mode = self.mode
            client = self.client
            host = self.target_host
            port = self.target_port

        error = None
        if mode == "live":
            try:
                snapshot = client.get_status()
            except BridgeError as exc:
                error = str(exc)
                snapshot = {
                    "type": "snapshot",
                    "platform": "disconnected",
                    "device": "/dev/pulseguard",
                    "summary": {
                        "uptime_ms": 0,
                        "sweep_count": 0,
                        "active_workers": 0,
                        "expired_workers": 0,
                        "total_beats": 0,
                        "total_missed_deadlines": 0,
                        "total_recoveries": 0,
                    },
                    "workers": [],
                    "events": [],
                }
        else:
            snapshot = self.sandbox.get_status()

        diagnostics = analyze_snapshot(snapshot)
        cli_preview = render_cli_preview(snapshot)
        return {
            "mode": mode,
            "target": {"host": host, "port": port, "error": error},
            "snapshot": snapshot,
            "diagnostics": diagnostics,
            "cli_preview": cli_preview,
        }

    def run_command(self, body: dict[str, Any]) -> dict[str, Any]:
        action = str(body.get("action", "")).upper().strip()
        if action == "SET_MODE":
            return self.set_mode(
                str(body.get("mode", "demo")),
                body.get("host"),
                body.get("port"),
            )

        with self.lock:
            mode = self.mode
            client = self.client

        if action == "FAULT":
            worker = str(body.get("worker", "")).strip()
            fault = str(body.get("fault", "STALL")).upper().strip()
            return client.inject_fault(worker, fault) if mode == "live" else self.sandbox.inject_fault(worker, fault)

        if action == "RECOVER":
            worker = str(body.get("worker", "")).strip()
            return client.recover_worker(worker) if mode == "live" else self.sandbox.recover_worker(worker)

        if action == "REGISTER":
            worker = str(body.get("worker", "")).strip()
            pid = int(body.get("pid", 5001))
            priority = int(body.get("priority", 15))
            timeout_ms = int(body.get("timeout_ms", 2000))
            if mode == "live":
                return client.register_worker(worker, pid, priority, timeout_ms)
            return self.sandbox.register_worker(worker, pid, priority, timeout_ms)

        if action == "RESET":
            return client.reset_counters() if mode == "live" else self.sandbox.reset_counters()

        raise ValueError(f"Unsupported action: {action}")


def call_optional_llm(payload: dict[str, Any], api_url: str, api_key: str, model: str) -> dict[str, Any]:
    """Optional operator-supplied OpenAI-compatible incident summary helper."""
    if not api_key:
        raise ValueError("No API key provided")
    clean_url = api_url.strip() or "https://api.openai.com/v1/chat/completions"
    clean_model = model.strip() or "gpt-4o-mini"

    prompt = (
        "Summarize these QNX /dev/pulseguard watchdog findings concisely in plain technical steps:\n"
        + json.dumps(
            {
                "summary": payload["snapshot"].get("summary", {}),
                "diagnostics": payload["diagnostics"],
                "recent_events": payload["snapshot"].get("events", [])[-8:],
            }
        )
    )
    req_body = json.dumps(
        {
            "model": clean_model,
            "messages": [
                {"role": "system", "content": "You are a QNX Neutrino systems engineer."},
                {"role": "user", "content": prompt},
            ],
            "temperature": 0.2,
        }
    ).encode("utf-8")

    req = urllib.request.Request(
        clean_url,
        data=req_body,
        headers={
            "Content-Type": "application/json",
            "Authorization": f"Bearer {api_key}",
        },
        method="POST",
    )
    try:
        with urllib.request.urlopen(req, timeout=15) as resp:
            raw = json.loads(resp.read().decode("utf-8"))
    except urllib.error.HTTPError as exc:
        detail = exc.read().decode("utf-8", errors="replace")
        raise RuntimeError(f"LLM endpoint HTTP {exc.code}: {detail[:240]}") from exc
    except OSError as exc:
        raise RuntimeError(f"LLM endpoint request failed: {exc}") from exc

    choices = raw.get("choices", [])
    content = ""
    if choices and isinstance(choices[0], dict):
        content = str(choices[0].get("message", {}).get("content", ""))
    return {"ok": True, "summary": content}


def make_handler(state: PulseHostState) -> type[BaseHTTPRequestHandler]:
    class PulseHandler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, format: str, *args: Any) -> None:  # noqa: A002
            return

        def _send_json(self, status: int, data: Any) -> None:
            raw = json.dumps(data, indent=2).encode("utf-8")
            self.send_response(status)
            self.send_header("Content-Type", "application/json; charset=utf-8")
            self.send_header("Content-Length", str(len(raw)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(raw)

        def _read_json_body(self) -> dict[str, Any]:
            length = int(self.headers.get("Content-Length", "0"))
            if not 0 <= length <= 262144:
                self.close_connection = True
                raise ValueError("Request body exceeds 256 KiB.")
            raw = self.rfile.read(length) if length > 0 else b"{}"
            if not raw.strip():
                return {}
            parsed = json.loads(raw.decode("utf-8"))
            if not isinstance(parsed, dict):
                raise ValueError("Expected JSON object")
            return parsed

        def do_GET(self) -> None:
            path = self.path.split("?", 1)[0]
            if path in {"/", "/index.html"}:
                html_path = STATIC_DIR / "index.html"
                raw = html_path.read_bytes()
                self.send_response(HTTPStatus.OK)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(raw)))
                self.end_headers()
                self.wfile.write(raw)
                return

            if path == "/api/health":
                payload = state.get_payload()
                connected = payload["target"]["error"] is None
                self._send_json(
                    HTTPStatus.OK if connected else HTTPStatus.SERVICE_UNAVAILABLE,
                    {
                        "ok": connected,
                        "mode": payload["mode"],
                        "platform": payload["snapshot"]["platform"],
                        "target": payload["target"],
                    },
                )
                return

            if path == "/api/snapshot":
                self._send_json(HTTPStatus.OK, state.get_payload())
                return

            if path == "/api/export":
                bundle = state.get_payload()
                raw = json.dumps(bundle, indent=2).encode("utf-8")
                self.send_response(HTTPStatus.OK)
                self.send_header("Content-Type", "application/json; charset=utf-8")
                self.send_header("Content-Disposition", 'attachment; filename="qnx-pulse-bundle.json"')
                self.send_header("Content-Length", str(len(raw)))
                self.end_headers()
                self.wfile.write(raw)
                return

            if path == "/api/stream":
                self.send_response(HTTPStatus.OK)
                self.send_header("Content-Type", "text/event-stream")
                self.send_header("Cache-Control", "no-cache")
                self.send_header("Connection", "close")
                self.close_connection = True
                self.end_headers()
                try:
                    for _ in range(300):
                        data = json.dumps(state.get_payload())
                        msg = f"data: {data}\n\n".encode("utf-8")
                        self.wfile.write(msg)
                        self.wfile.flush()
                        time.sleep(0.45)
                except (BrokenPipeError, ConnectionResetError, OSError):
                    return
                return

            self._send_json(HTTPStatus.NOT_FOUND, {"ok": False, "error": "not found"})

        def do_POST(self) -> None:
            path = self.path.split("?", 1)[0]
            if self.headers.get_content_type() != "application/json":
                self.close_connection = True
                self._send_json(HTTPStatus.UNSUPPORTED_MEDIA_TYPE, {"ok": False, "error": "Expected application/json"})
                return
            try:
                body = self._read_json_body()
            except (json.JSONDecodeError, ValueError) as exc:
                self._send_json(HTTPStatus.BAD_REQUEST, {"ok": False, "error": str(exc)})
                return

            if path == "/api/pidin":
                try:
                    bundle = state.get_payload()
                    if bundle["target"]["error"]:
                        self._send_json(HTTPStatus.SERVICE_UNAVAILABLE, {"error": "Reconnect the bridge first."})
                        return
                    report = analyze_threads(body.get("capture", ""), bundle["snapshot"])
                    report["source"] = "synthetic example" if body.get("example") is True else "pasted capture"
                    bundle["pidin"] = report
                    self._send_json(HTTPStatus.OK, bundle)
                except ValueError as exc:
                    self._send_json(HTTPStatus.BAD_REQUEST, {"error": str(exc)})
                return

            if path == "/api/command":
                try:
                    result = state.run_command(body)
                    self._send_json(HTTPStatus.OK, result)
                except (ValueError, KeyError, TypeError, OverflowError) as exc:
                    self._send_json(HTTPStatus.BAD_REQUEST, {"ok": False, "error": str(exc)})
                except BridgeError as exc:
                    self._send_json(HTTPStatus.BAD_GATEWAY, {"ok": False, "error": str(exc)})
                return

            if path == "/api/analyze-ai":
                supplied_key = str(body.get("api_key", "")).strip()
                api_key = supplied_key or os.environ.get("PULSE_LLM_API_KEY", "").strip()
                api_url = (str(body.get("api_url", "")).strip() if supplied_key
                           else os.environ.get("PULSE_LLM_API_URL", "").strip())
                model = str(body.get("model", "")).strip()
                if not api_key:
                    payload = state.get_payload()
                    self._send_json(
                        HTTPStatus.OK,
                        {
                            "ok": True,
                            "source": "offline-deterministic",
                            "diagnostics": payload["diagnostics"],
                        },
                    )
                    return
                try:
                    result = call_optional_llm(state.get_payload(), api_url, api_key, model)
                    result["source"] = "external-endpoint"
                    self._send_json(HTTPStatus.OK, result)
                except (ValueError, RuntimeError) as exc:
                    self._send_json(HTTPStatus.BAD_GATEWAY, {"ok": False, "error": str(exc)})
                return

            self._send_json(HTTPStatus.NOT_FOUND, {"ok": False, "error": "not found"})

    return PulseHandler


def create_server(
    listen_host: str = "127.0.0.1",
    listen_port: int = 8765,
    target_host: str = "127.0.0.1",
    target_port: int = 17700,
    mode: str = "auto",
) -> tuple[ThreadingHTTPServer, PulseHostState]:
    state = PulseHostState(target_host=target_host, target_port=target_port, start_mode=mode)
    server = ThreadingHTTPServer((listen_host, listen_port), make_handler(state))
    return server, state


def main() -> None:
    parser = argparse.ArgumentParser(description="QNX-Pulse Host Developer Inspector")
    parser.add_argument("--listen-host", default="127.0.0.1")
    parser.add_argument("--listen-port", type=int, default=8765)
    parser.add_argument("--target-host", default="127.0.0.1")
    parser.add_argument("--target-port", type=int, default=17700)
    parser.add_argument("--mode", choices=["auto", "live", "demo"], default="auto")
    args = parser.parse_args()

    server, state = create_server(
        listen_host=args.listen_host,
        listen_port=args.listen_port,
        target_host=args.target_host,
        target_port=args.target_port,
        mode=args.mode,
    )
    print(f"QNX-Pulse Host Inspector listening on http://{args.listen_host}:{args.listen_port} (mode={state.mode})")
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        state.close()
        server.server_close()


if __name__ == "__main__":
    main()

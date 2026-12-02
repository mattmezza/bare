#!/usr/bin/env python3
"""Verify OTLP HTTP JSON export, privacy, and a durable child span."""
import http.client
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import queue
import select
import subprocess
import sys
from tempfile import TemporaryDirectory
import threading


def exercise(app, folder):
    received = queue.Queue()
    failed = threading.Event()

    class Receiver(BaseHTTPRequestHandler):
        def do_POST(self):
            assert self.path == "/v1/traces"
            assert self.headers["Content-Type"] == "application/json"
            body = self.rfile.read(int(self.headers["Content-Length"]))
            assert b"sensitive title" not in body and b"/acme/" not in body and b"Bearer" not in body
            for group in json.loads(body)["resourceSpans"]:
                assert group["resource"]["attributes"] == [
                    {"key": "service.name", "value": {"stringValue": "bare-trace-test"}}
                ]
                for scope in group["scopeSpans"]:
                    assert scope["scope"]["name"] == "bare"
                    for span in scope["spans"]:
                        assert int(span["endTimeUnixNano"]) >= int(span["startTimeUnixNano"])
                        received.put(span)
            status = 503 if failed.is_set() else 200
            self.send_response(status)
            self.send_header("Content-Length", "2")
            self.end_headers()
            self.wfile.write(b"{}")

        def log_message(self, *_):
            pass

    collector = ThreadingHTTPServer(("127.0.0.1", 0), Receiver)
    thread = threading.Thread(target=collector.serve_forever, daemon=True)
    thread.start()
    inbox = folder / "mail"
    inbox.mkdir(mode=0o700)
    env = dict(os.environ, BARE_DB=str(folder / "app.db"), BARE_MAIL_DIR=str(inbox),
               BARE_LISTEN="127.0.0.1:0", BARE_LOG_REQUESTS="0", BARE_OTEL_SAMPLE="10000",
               BARE_OTEL_SERVICE_NAME="bare-trace-test", BARE_TRUST_TRACEPARENT="1",
               BARE_METRICS_KEY="f" * 64,
               BARE_OTEL_TRACES_ENDPOINT=f"http://127.0.0.1:{collector.server_port}/v1/traces")

    def cli(*args):
        return subprocess.check_output([app, *args], cwd=folder, env=env, timeout=10).decode().strip()

    cli("migrate", "apply")
    cli("bootstrap", "acme", "Acme", "https://fixture.invalid", "owner", "owner@example.test")
    token = cli("token", "acme", "1")
    server = subprocess.Popen([app, "serve"], cwd=folder, env=env, text=True, stdout=subprocess.PIPE)
    try:
        assert select.select([server.stdout], [], [], 10)[0]
        address = server.stdout.readline().strip().removeprefix("listening http://")
        assert address.startswith("127.0.0.1:")
        origin = f"http://{address}"
        trace = "a7" * 16
        upstream = "01" * 8

        def call(method, path, headers, body=None):
            conn = http.client.HTTPConnection(address, timeout=5)
            try:
                conn.request(method, path, body, headers)
                response = conn.getresponse()
                return response.status, response.read()
            finally:
                conn.close()

        status, _ = call("POST", "/api/workspaces/acme/issues",
                         {"Origin": origin, "Authorization": f"Bearer {token}", "Content-Type": "application/json",
                          "traceparent": f"00-{trace}-{upstream}-01"},
                         json.dumps({"issue_id": "sample", "title": "sensitive title"}))
        assert status == 200
        cli("worker", "--once")
        try:
            spans = [received.get(timeout=6), received.get(timeout=6)]
        except queue.Empty as error:
            _, metrics = call("GET", "/metrics", {"Authorization": "Bearer " + env["BARE_METRICS_KEY"]})
            raise RuntimeError(f"Missing spans from collector. Export counters:\n{metrics.decode()}") from error
        request = next(span for span in spans if span["kind"] == 2)
        worker = next(span for span in spans if span["kind"] == 5)
        assert request["name"] == "POST /api/workspaces/{workspace_id}/issues"
        assert request["traceId"] == worker["traceId"] == trace
        assert request["parentSpanId"] == upstream and worker["parentSpanId"] == request["spanId"]
        assert worker["spanId"] != request["spanId"] and worker["name"] == "job.process"
        assert {attr["key"] for attr in request["attributes"]} >= {"http.route", "bare.queue.ms", "bare.send.ms"}

        failed.set()
        assert call("GET", "/health/live", {"traceparent": "00-invalid"})[0] == 200
        failed_span = received.get(timeout=6)
        assert "parentSpanId" not in failed_span and failed_span["traceId"] != trace
        failed.clear()
        for _ in range(12):
            status, metrics = call("GET", "/metrics", {"Authorization": "Bearer " + env["BARE_METRICS_KEY"]})
            if b"bare_trace_spans_failed_total 1" in metrics:
                break
            threading.Event().wait(0.05)
        assert status == 200 and b"bare_trace_spans_failed_total 1" in metrics
    finally:
        server.terminate()
        assert server.wait(timeout=10) == 0
        collector.shutdown()
        collector.server_close()
        thread.join(5)
    print("Trace export: OTLP/HTTP JSON, linked SQLite job, redaction, and collector failure passed")


if __name__ == "__main__":
    with TemporaryDirectory(prefix="bare-trace-") as temporary:
        exercise(Path(sys.argv[1]).resolve(), Path(temporary))

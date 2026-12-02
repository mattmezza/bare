#!/usr/bin/env python3
"""Exercise protected metric scraping and trace-correlated logs through real collectors."""
import contextlib
import http.client
import json
import os
from pathlib import Path
import select
import socket
import sqlite3
import subprocess
import sys
from tempfile import TemporaryDirectory
import time
from urllib.parse import urlencode


ROOT = Path(__file__).resolve().parents[1]
COLLECTOR = "otel/opentelemetry-collector:0.166.0"
PROMETHEUS = "prom/prometheus:v3.16.0"


def port():
    with socket.socket() as listener:
        listener.bind(("127.0.0.1", 0))
        return listener.getsockname()[1]


def fetch(address, path, headers=None, method="GET", data=None):
    client = http.client.HTTPConnection(address, timeout=5)
    try:
        client.request(method, path, data, headers or {})
        result = client.getresponse()
        return result.status, result.read()
    finally:
        client.close()


def require_until(check, seconds=30):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        try:
            result = check()
            if result:
                return result
        except (OSError, http.client.HTTPException, json.JSONDecodeError):
            pass
        time.sleep(0.1)
    raise AssertionError(f"Timed out waiting for {check.__name__}")


@contextlib.contextmanager
def container(directory, name, image, options, arguments):
    name = f"bare-telemetry-{directory.name}-{name}"
    with (directory / f"{name}.txt").open("w+") as output:
        command = ["docker", "run", "--rm", "--name", name, "--network", "host",
                   "--user", f"{os.getuid()}:{os.getgid()}", "--mount", f"type=bind,src={directory},dst=/fixture",
                   "--mount", f"type=bind,src={ROOT / 'config'},dst=/etc/bare,readonly", *options, image, *arguments]
        process = subprocess.Popen(command, stdout=output, stderr=subprocess.STDOUT)
        try:
            yield
        except BaseException:
            output.seek(0)
            print(output.read()[-8000:], file=sys.stderr)
            raise
        finally:
            if process.poll() is None:
                subprocess.run(["docker", "stop", "-t", "2", name], capture_output=True, timeout=10)
                if process.poll() is None:
                    process.terminate()
            process.wait(timeout=10)


def telemetry(directory, signal):
    path = directory / (signal + ".jsonl")
    return [json.loads(line) for line in path.read_text().splitlines()]


def exercise(app, directory):
    with contextlib.ExitStack() as processes:
        collector_address = f"127.0.0.1:{port()}"
        prometheus_address = f"127.0.0.1:{port()}"
        service = "bare-observability-test"
        metrics_key = "c" * 64
        (directory / "metrics.key").write_text(metrics_key)
        out = directory / "events"
        out.mkdir()
        inbox = directory / "mail"
        inbox.mkdir(mode=0o700)
        env = {key: value for key, value in os.environ.items() if not key.startswith("BARE_")}
        database = directory / "app.db"
        env.update(BARE_DB=str(database), BARE_MAIL_DIR=str(inbox), BARE_LISTEN="127.0.0.1:0",
                   BARE_METRICS_KEY=metrics_key, BARE_ACTOR_REQUESTS="2", BARE_OTEL_SAMPLE="10000",
                   BARE_OTEL_SERVICE_NAME=service, BARE_OTEL_TRACES_ENDPOINT=f"http://{collector_address}/v1/traces")
        worker_log = processes.enter_context((out / "worker.log").open("w"))
        web_log = processes.enter_context((out / "web.log").open("w"))

        def cli(*args):
            return subprocess.check_output([app, *args], cwd=directory, env=env, timeout=10, stderr=worker_log).decode().strip()

        cli("migrate", "apply")
        cli("bootstrap", "private-workspace", "Private", "https://fixture.invalid", "owner", "owner@example.test")
        token = cli("token", "private-workspace", "1")
        server = subprocess.Popen([app, "serve"], env=env, cwd=directory, stdout=subprocess.PIPE, stderr=web_log, text=True)

        def stop_server():
            server.terminate()
            assert server.wait(timeout=10) == 0
            server.stdout.close()

        processes.callback(stop_server)
        assert select.select([server.stdout], [], [], 10)[0]
        address = server.stdout.readline().strip().removeprefix("listening http://")
        assert address.startswith("127.0.0.1:")
        exporters = {f"file/{signal}": {"path": f"/fixture/{signal}.jsonl"} for signal in ("traces", "logs", "metrics")}
        pipelines = {signal: {"exporters": [f"file/{signal}"]} for signal in ("traces", "logs", "metrics")}
        (directory / "export.json").write_text(json.dumps({"exporters": exporters, "service": {"pipelines": pipelines}}))
        collector_options = ["-e", f"BARE_OTEL_RECEIVER={collector_address}", "-e", f"BARE_OTEL_SERVICE_NAME={service}",
                             "-e", f"BARE_METRICS_TARGET={address}", "-e", "BARE_METRICS_TOKEN_FILE=/fixture/metrics.key",
                             "-e", "BARE_LOG_FILES=/fixture/events/*.log"]
        processes.enter_context(container(directory, "collector", COLLECTOR, collector_options,
                                          ["--config=/etc/bare/otel-observability.yml", "--config=/fixture/export.json"]))

        def ready_collector():
            return fetch(collector_address, "/v1/traces", {"Content-Type": "application/json"}, "POST", "{}")[0] == 200

        require_until(ready_collector, 90)
        metrics_headers = {"Authorization": f"Bearer {metrics_key}"}
        api_headers = {"Authorization": f"Bearer {token}", "Origin": f"http://{address}", "Content-Type": "application/json"}
        api = "/api/workspaces/private-workspace/issues"
        assert fetch(address, "/metrics")[0] == 401
        assert fetch(address, "/metrics", api_headers)[0] == 401
        assert fetch(address, api, api_headers, "POST", '{"issue_id":"sample","title":"sensitive title"}')[0] == 200
        cli("worker", "--once")
        with contextlib.closing(sqlite3.connect(database)) as db:
            db.execute("BEGIN IMMEDIATE")
            assert fetch(address, api, api_headers, "POST", '{"issue_id":"busy","title":"blocked"}')[0] == 503
            db.rollback()
            assert fetch(address, api, api_headers)[0] == 429
            db.execute("INSERT INTO bare_jobs(kind,payload,locale,available_at,max_attempts) VALUES ('fixture','{}','en',0,2)")
            db.commit()
            cli("worker", "--once")
            db.execute("UPDATE bare_jobs SET available_at=0 WHERE kind='fixture'")
            db.commit()
            cli("worker", "--once")
            db.execute("INSERT INTO bare_jobs(kind,payload,locale,available_at,max_attempts,attempts,lease_until,state)"
                       " VALUES ('expired','{}','en',0,1,1,1,'running')")
            db.commit()
            cli("worker", "--once")
            db.execute("DELETE FROM bare_jobs WHERE state='failed'")
            db.commit()

        http_status, metrics = fetch(address, "/metrics", metrics_headers)
        assert http_status == 200
        for expected in (b'bare_http_duration_seconds_bucket{stage="queue",le="+Inf"}',
                         b'bare_http_responses_total{status_class="5xx"} 1',
                         b'bare_db_busy_total{source="sqlite"} 1', b'bare_rate_limit_rejections_total 1',
                         b'bare_job_metrics_up 1', b'bare_job_retries_total 1', b'bare_job_failures_total 2'):
            assert expected in metrics, expected
        scrape = (ROOT / "config/prometheus.yml").read_text().replace("127.0.0.1:8080", address)
        (directory / "prometheus.yml").write_text(scrape.replace("../build/observability/metrics.key", "/fixture/metrics.key"))
        processes.enter_context(container(directory, "prometheus", PROMETHEUS, [], ["--config.file=/fixture/prometheus.yml",
            "--storage.tsdb.path=/fixture/database", f"--web.listen-address={prometheus_address}"]))

        def queue_p95():
            query = 'histogram_quantile(0.95, bare_http_duration_seconds_bucket{stage="queue"})'
            status, data = fetch(prometheus_address, "/api/v1/query?" + urlencode({"query": query}))
            return status == 200 and json.loads(data)["data"]["result"]

        assert float(require_until(queue_p95, 90)[0]["value"][1]) >= 0

        def linked_telemetry():
            logs = [record for group in telemetry(directory, "logs") for resource in group["resourceLogs"]
                    for scope in resource["scopeLogs"] for record in scope["logRecords"]]
            spans = [span for group in telemetry(directory, "traces") for resource in group["resourceSpans"]
                     for scope in resource["scopeSpans"] for span in scope["spans"]]
            post = next((span for span in spans if span["name"] == "POST /api/workspaces/{workspace_id}/issues" and
                         any(item["key"] == "http.response.status_code" and item["value"].get("intValue") == "200"
                             for item in span["attributes"])), None)
            if post is None:
                return False
            job = next((span for span in spans if span.get("parentSpanId") == post["spanId"]), None)
            if job is None:
                return False
            for span, event in ((post, "http.request.completed"), (job, "job.attempt.completed")):
                if not any(log.get("spanId") == span["spanId"] and log.get("traceId") == span["traceId"] and
                           log.get("severityText") == "INFO" and log["body"].get("stringValue") == event for log in logs):
                    return False
            metrics = [metric["name"] for group in telemetry(directory, "metrics") for resource in group["resourceMetrics"]
                       for scope in resource["scopeMetrics"] for metric in scope["metrics"]]
            return "bare_http_duration_seconds" in metrics and any(name.startswith("bare_job_failures") for name in metrics)

        require_until(linked_telemetry)
        for signal in ("logs", "traces", "metrics"):
            exported = (directory / (signal + ".jsonl")).read_text()
            assert all(secret not in exported for secret in ("sensitive title", "private-workspace", token, metrics_key))

        for _ in range(175):
            assert fetch(address, "/health/live")[0] == 200
        status, report = fetch(address, "/metrics", metrics_headers)
        assert status == 200 and len(report) > 8192
        print("Observability: authenticated Prometheus scrape and p95 query, job counters, SQLite pressure, and correlated OTLP signals passed")


if __name__ == "__main__":
    with TemporaryDirectory(prefix="bare-observe-") as temporary:
        exercise(Path(sys.argv[1]).resolve(), Path(temporary))

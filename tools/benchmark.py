#!/usr/bin/env python3
"""Benchmark mixed authenticated issue requests against the real HTTP app."""
import argparse
from concurrent.futures import ThreadPoolExecutor
import http.client
import json
import math
import os
from pathlib import Path
import re
import select
import socket
import subprocess
import sys
import tempfile
import threading
import time

ISSUES = "/workspaces/acme/issues"
API = "/api" + ISSUES


def percentile(values, portion):
    return round(sorted(values)[max(0, math.ceil(portion * len(values)) - 1)] / 1_000_000, 3)


def process_stats(pid):
    stat = Path(f"/proc/{pid}/stat").read_text().rsplit(")", 1)[1].split()
    cpu = (int(stat[11]) + int(stat[12])) / os.sysconf("SC_CLK_TCK")
    status = Path(f"/proc/{pid}/status").read_text()
    peak = int(re.search(r"^VmHWM:\s+(\d+)", status, re.MULTILINE)[1])
    return cpu, peak


def memory_snapshot(pid):
    rollup = Path(f"/proc/{pid}/smaps_rollup").read_text()
    sizes = {key: int(value) for key, value in re.findall(r"^(\w+):\s+(\d+) kB$", rollup, re.MULTILINE)}
    return {"rss_kib": sizes["Rss"], "pss_kib": sizes["Pss"],
            "private_kib": sizes["Private_Clean"] + sizes["Private_Dirty"]}


def memory_under_load(pid, load, interval):
    samples = [memory_snapshot(pid)]
    done = threading.Event()
    with ThreadPoolExecutor(max_workers=1) as sampler:
        def sample():
            while not done.wait(interval):
                samples.append(memory_snapshot(pid))

        measured = sampler.submit(sample)
        try:
            results, elapsed, cpu, high_water = load()
        finally:
            done.set()
        measured.result()
    final = memory_snapshot(pid)
    samples.append(final)
    memory = {"samples": len(samples), "sample_interval_ms": round(interval * 1000),
              "sampled_peak": {key: max(sample[key] for sample in samples) for key in final},
              "after_load": final, "kernel_rss_high_water_kib": high_water}
    return results, elapsed, cpu, memory


def benchmark(app, requests, clients, cpus, seed_issues, interval, cache_kib, idempotent_writes, observability):
    with tempfile.TemporaryDirectory(prefix="bare-benchmark-") as directory:
        with socket.socket() as listener:
            listener.bind(("127.0.0.1", 0))
            port = listener.getsockname()[1]
        origin = f"http://127.0.0.1:{port}"
        broker_key = "local-benchmark-secret-" * 3
        host_environment = {key: value for key, value in os.environ.items() if not key.startswith("BARE_")}
        environment = dict(host_environment, BARE_DB=str(Path(directory) / "app.db"), BARE_LOG_REQUESTS="0",
                           BARE_LOG_LEVEL="off",
                           BARE_INSECURE_LOOPBACK="1", BARE_LISTEN=f"127.0.0.1:{port}",
                           BARE_BROKER_KEY=broker_key, BARE_OIDC_ISSUER="https://benchmark.invalid")
        if observability in ("metrics", "both"):
            environment["BARE_METRICS_KEY"] = "c" * 64
        logging = observability in ("logs", "both")
        if logging:
            environment.update(BARE_LOG_REQUESTS="1", BARE_LOG_LEVEL="info")
        if cache_kib is not None:
            environment["BARE_DB_CACHE_KIB"] = str(cache_kib)

        def run(*args):
            return subprocess.check_output([app, *args], env=environment, text=True).strip()

        run("migrate", "apply")
        run("bootstrap", "acme", "Acme", "https://benchmark.invalid", "benchmark", "bench@example.test")
        token = run("token", "acme", "1")
        affinity = sorted(os.sched_getaffinity(0))[:cpus]
        command = ["taskset", "-c", ",".join(str(cpu) for cpu in affinity), app, "serve"]
        with (Path(directory) / "server.log").open("wb") as log, subprocess.Popen(
                command, env=environment, stdout=subprocess.PIPE, stderr=log if logging else None, text=True) as server:
            try:
                if not select.select([server.stdout], [], [], 10)[0] or not server.stdout.readline().startswith("listening "):
                    raise RuntimeError("benchmark app failed to report readiness")
                at_start = memory_snapshot(server.pid)

                def call(method, path, headers, body=None):
                    connection = http.client.HTTPConnection("127.0.0.1", port, timeout=5)
                    try:
                        connection.request(method, path, body, headers)
                        response = connection.getresponse()
                        return response.status, response.getheaders(), response.read()
                    finally:
                        connection.close()

                broker = {"X-Bare-Broker": broker_key, "X-Bare-Subject": "benchmark",
                          "X-Bare-Email": "bench@example.test", "Origin": origin,
                          "Content-Type": "application/x-www-form-urlencoded"}
                code, headers, _ = call("POST", "/auth/login", broker, "invitation=")
                assert code == 303
                cookie = next(value.split(";", 1)[0] for key, value in headers if key.lower() == "set-cookie")
                html = {"Cookie": cookie, "HX-Request": "true", "HX-Request-Type": "partial"}
                api = {"Authorization": f"Bearer {token}", "Content-Type": "application/json", "Origin": origin}
                for index in range(seed_issues):
                    payload = json.dumps({"issue_id": f"issue-{index:06}", "title": f"Initial issue {index:06}"})
                    code, _, _ = call("POST", API, api, payload)
                    assert code == 200
                barrier = threading.Barrier(clients)
                def load(client):
                    latencies, failures = [], {}
                    round_trips = 0
                    barrier.wait(timeout=10)
                    for index in range(client, requests, clients):
                        # A stride relatively prime to ordinary power-of-ten seeds
                        # spreads point reads and writes across the seeded rows.
                        issue = f"issue-{(index * 3571) % seed_issues:06}"
                        start = time.perf_counter_ns()
                        try:
                            round_trips += 1
                            if index % 10 < 7:
                                status, _, body = call("GET", f"{ISSUES}/{issue}", html)
                                if status == 200 and b'id="issue-editor"' not in body:
                                    status = "missing_fragment"
                            elif index % 10 < 9:
                                status, _, _ = call("GET", API + "?limit=20", api)
                            else:
                                status, headers, _ = call("GET", f"{API}/{issue}", api)
                                if status == 200:
                                    etag = next(value for key, value in headers if key.lower() == "etag")
                                    edit_headers = {**api, "If-Match": etag}
                                    if idempotent_writes:
                                        edit_headers["Idempotency-Key"] = f"edit-{index}"
                                    round_trips += 1
                                    status, _, _ = call("PATCH", f"{API}/{issue}", edit_headers,
                                                        json.dumps({"title": f"Changed {index}"}))
                        except (OSError, http.client.HTTPException) as error:
                            status = type(error).__name__
                        latencies.append(time.perf_counter_ns() - start)
                        if status != 200:
                            failures[str(status)] = failures.get(str(status), 0) + 1
                    return latencies, failures, round_trips

                def measured_load():
                    before, _ = process_stats(server.pid)
                    start = time.perf_counter()
                    with ThreadPoolExecutor(max_workers=clients) as pool:
                        results = list(pool.map(load, range(clients)))
                    elapsed = time.perf_counter() - start
                    after, peak = process_stats(server.pid)
                    return results, elapsed, round(after - before, 3), peak

                def log_counts():
                    if observability != "both":
                        return {}
                    status, _, body = call("GET", "/metrics", {"Authorization": "Bearer " + environment["BARE_METRICS_KEY"]})
                    assert status == 200
                    return {key.removeprefix("bare_log_records_").removesuffix("_total"): int(value) for key, value in
                            (line.split() for line in body.decode().splitlines() if line.startswith("bare_log_records_"))}

                before_logs = log_counts()
                after_seed = memory_snapshot(server.pid)
                results, elapsed, cpu, memory = memory_under_load(server.pid, measured_load, interval)
                observed_logs = {key: value - before_logs[key] for key, value in log_counts().items()}
                memory.update(after_start=at_start, after_seed=after_seed)
                milliseconds = [value for values, _, _ in results for value in values]
                round_trips = sum(count for _, _, count in results)
                failures = {}
                for _, errors, _ in results:
                    for key, count in errors.items():
                        failures[key] = failures.get(key, 0) + count
                return {"operations": requests, "requests": round_trips, "clients": clients, "server_cpus": affinity,
                        "workers": 4, "queue_depth": 32, "connection_limit": 128,
                        "database": f"SQLite WAL synchronous=FULL, seeded with {seed_issues} issues",
                        "cache_kib_override": cache_kib,
                        "mix": "70% HTML fragments, 20% JSON lists, 10% JSON detail and conditional write with job enqueue",
                        "idempotent_writes": idempotent_writes,
                        "observability": observability, "log_records_during_measurement": observed_logs,
                        "duration_seconds": round(elapsed, 3), "requests_per_second": round(round_trips / elapsed, 1),
                        "operations_per_second": round(requests / elapsed, 1),
                        "p50_ms": percentile(milliseconds, 0.50), "p95_ms": percentile(milliseconds, 0.95),
                        "p99_ms": percentile(milliseconds, 0.99),
                        "server_cpu_seconds": cpu, "memory": memory, "failures": failures,
                        "passive_checkpoint_after_load": json.loads(run("checkpoint"))}
            finally:
                server.terminate()
                server.wait(timeout=10)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("app", type=Path)
    parser.add_argument("--requests", type=int, default=5000, help="Number of logical operations")
    parser.add_argument("--idempotent-writes", action="store_true", help="Record successful writes in the replay ledger")
    parser.add_argument("--observability", choices=("off", "metrics", "logs", "both"), default="off",
                        help="Enable runtime histograms and/or JSON request logs to a temporary file. OTLP stays disabled.")
    parser.add_argument("--clients", type=int, default=8)
    parser.add_argument("--cpus", type=int, default=2)
    parser.add_argument("--seed-issues", type=int, default=100)
    parser.add_argument("--sample-ms", type=int, default=50)
    parser.add_argument("--cache-kib", type=int, help="Override the starter's suggested SQLite cache size per connection")
    parser.add_argument("--max-rss-kib", type=int, help="Fail if sampled peak RSS exceeds this budget")
    args = parser.parse_args()
    if not 1 <= args.clients <= args.requests or min(args.cpus, args.seed_issues, args.sample_ms) < 1:
        parser.error("require positive counts and at least one request per client")
    if args.cache_kib is not None and not 0 <= args.cache_kib <= 65536:
        parser.error("--cache-kib must be between 0 and 65536")
    if args.max_rss_kib is not None and args.max_rss_kib < 1:
        parser.error("--max-rss-kib must be positive")
    if args.idempotent_writes and args.requests // 10 > 4096:
        parser.error("The fixture uses one replay key per write and the ledger holds 4096 live keys.")
    results = benchmark(str(args.app.resolve()), args.requests, args.clients, args.cpus,
                        args.seed_issues, args.sample_ms / 1000, args.cache_kib, args.idempotent_writes, args.observability)
    print(json.dumps(results, indent=2))
    peak_rss = results["memory"]["sampled_peak"]["rss_kib"]
    if args.max_rss_kib is not None and peak_rss > args.max_rss_kib:
        print(f"Peak sampled RSS {peak_rss} KiB exceeded {args.max_rss_kib} KiB.", file=sys.stderr)
        return 1
    return int(bool(results["failures"]))


if __name__ == "__main__":
    raise SystemExit(main())

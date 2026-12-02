---
description: Reproduce bare's authenticated performance and memory benchmark, and understand the limits behind the figures.
---

# Performance and memory

The benchmark runs the real team starter over localhost. It signs in, creates a fixture workspace, and makes a mix of authenticated htmx fragment reads, JSON lists, and JSON writes. Each write updates SQLite and enqueues a durable job. SQLite runs with WAL and `synchronous=FULL`.

## Measured footprint

The 0.6.0 static Linux amd64 release was tested with 20,000 seeded issues and eight clients making 8,000 authenticated requests. The server used two logical CPUs, four workers, a queue depth of 32 and a connection cap of 128. The run reports latency, throughput, CPU time, memory and HTTP failures. [0.6.0 release and measurements](https://github.com/mattmezza/bare/releases/tag/v0.6.0)

## Conditional write workload

A stripped static Linux amd64 team starter served 4,000 authenticated operations on an Intel Core Ultra 5 235U with two logical CPUs. Eight clients shared four request workers, a queue of 32 and a limit of 128 connections. SQLite started with 3,000 issues and used WAL with full synchronization. Of the operations, 70% fetched an htmx fragment, 20% fetched a JSON list and 10% fetched a fresh ETag then sent a keyed PATCH that updated an issue and enqueued a job in the same transaction.

| Metric | Observed |
| --- | ---: |
| Logical operations per second | 803.0 |
| HTTP requests per second | 883.3 |
| Operation latency p50 / p95 / p99 | 7.835 / 21.535 / 30.413 ms |
| Server CPU time | 1.96 s |
| Sampled RSS at startup / peak | 6.20 / 7.59 MiB |
| Kernel RSS high-water estimate | 7.72 MiB |
| HTTP and transport failures | 0 of 4,400 requests |

This is one run of commit `59cac13`. Each edit includes two HTTP requests in its latency. The worker, optional image and network builds, and rate limiting were outside this measurement. Existing benchmark releases use different workloads. [Raw run](evidence/conditional-write-workload.json)

## Observability overhead

The same static amd64 binary ran three interleaved trials per setting on a shared development machine. Each trial used the conditional write workload above and handled 4,400 HTTP requests. The enabled setting recorded stage histograms and wrote JSON request logs to a local file. The comparison covers the web server process. OTLP export, the collector and the job worker were outside the measurement.

| Median across trials | Metrics and logging off | Metrics and logging on |
| --- | ---: | ---: |
| Peak sampled RSS | 7.70 MiB | 7.84 MiB |
| Server CPU time | 1.80 s | 2.33 s |
| HTTP requests per second | 1,106.5 | 919.5 |
| Operation p50 / p95 / p99 | 6.318 / 16.998 / 24.636 ms | 7.144 / 20.786 / 33.697 ms |
| Failed HTTP requests across trials | 0 | 0 |

The median memory increase was 152 KiB. The enabled trials dropped seven log records in total, all in one trial. Throughput varied between trials on the shared machine, so treat the CPU and latency numbers as observations under that workload. [Raw runs and binary checksum](evidence/observability-workload.json)

## Earlier memory comparison

The v0.4.0 work lowered peak sampled RSS to **6.90 MiB**, about **24% less** than v0.3.0, with similar throughput and tail latency. These are medians of three interleaved runs per build on an Intel Core Ultra 5 235U running Linux 7.2.11. Both binaries were stripped, static amd64 musl builds. The load used the same request mix and limits described above.

| Metric | v0.3.0 | v0.4.0 memory changes |
| --- | ---: | ---: |
| RSS on startup | 6.13 MiB | 5.49 MiB |
| Peak sampled RSS | 9.04 MiB | 6.90 MiB |
| Peak sampled PSS | 9.03 MiB | 6.89 MiB |
| Peak sampled private memory | 9.03 MiB | 6.89 MiB |
| Kernel RSS high-water estimate | 9.07 MiB | 6.84 MiB |
| Requests per second | 2,004.7 | 2,016.1 |
| p50 / p95 / p99 | 3.825 / 6.246 / 7.531 ms | 3.804 / 6.193 / 7.441 ms |
| Server CPU per 8,000 requests | 1.71 s | 1.69 s |
| Failed requests across three runs | 0 | 0 |

This is a before-and-after measurement of the combined change. The four-connection starter pool, 512 KiB cache setting and request allocation change were tested together. [Raw measurements](evidence/memory-workload.json)

## Repeat the measurement

From the checkout, build the static application and run the Linux benchmark.

```sh
tools/static.sh
python3 tools/benchmark.py starters/team/build/static/app \
  --seed-issues 20000 --requests 8000 --clients 8 --cpus 2
```

For the conditional write workload above, pass `--seed-issues 3000 --requests 4000 --clients 8 --cpus 2 --idempotent-writes`. The `--requests` argument sets the number of logical operations. Each conditional edit adds its ETag lookup to the reported HTTP request count.

Add `--observability both` to enable HTTP histograms and JSON request logs during a measurement. Use `--observability off` for the baseline.

The Python driver uses independent connections and reports client-side p50, p95 and p99 wall latency, throughput, status failures, application CPU time and SQLite checkpoint results. It samples Linux `smaps_rollup` before seeding, during the measured load and after it. RSS counts resident pages mapped to the process. PSS apportions shared pages. Private memory is the sum of private clean and dirty resident pages. The periodic sample may miss short peaks, so the report includes the kernel's RSS high-water estimate as well.

The amd64 CI job checks a smaller mixed workload against a 12 MiB sampled RSS budget with `--max-rss-kib 12288`. It runs the static team process with observability off and again with metrics and logs enabled.

Measurements apply to the bare server process. The driver, reverse proxy, identity broker, standalone job worker, kernel page cache outside the process and remote hops are outside the measurement. Run the same workload on the same host when comparing changes. The test exercises ordinary requests. Measure long-lived streams, uploads and your own query mix separately.

## Where memory goes

The server bounds connections and queue depth, allocates request state as it is needed, and frees it at request completion. Each small request allocation uses one aligned block, with separate sanitizer-visible blocks in address-sanitized builds. File transfers use a fixed-size disk transfer buffer per admitted slot. The trace ring, exporter and verified-actor limiter allocate their buffers only when enabled. The team starter uses four SQLite connections for four server workers and a 512 KiB suggested page-cache size per connection. CLI and worker processes use one connection.

The SQLite setting controls a suggested cache size. SQLite also uses memory for statements, lookaside slots and WAL state. Use `--cache-kib 0` in the benchmark or `BARE_DB_CACHE_KIB=0` on the starter to request SQLite's default. [SQLite interface](../include/bare_db.h) · [Benchmark source](../tools/benchmark.py) · [Runtime architecture](architecture.md)

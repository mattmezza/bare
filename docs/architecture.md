---
description: How bare dispatches requests, manages memory, uses C17 and runs as an executable or a native library.
---

# How bare is built

bare is a C library, a command-line project tool, and an editable reference app. `libbare` owns the HTTP lifecycle, request memory, typed binding, and storage primitives. The `bare` CLI scaffolds a project, runs Make, and coordinates the development loop. Your application owns its policies, SQL, HTML and command-line operations.

## Request ownership

| Where | Work | Lifetime |
| --- | --- | --- |
| Reactor | Listen, receive bounded requests, drive timers and send replies | One reactor thread per server instance |
| Request worker | Match routes, authorize, bind, call services and render | One worker until the handler returns |
| SQLite connection | Run a scoped transaction and reuse prepared statements | Borrowed by one calling thread until the transaction ends |
| Disk worker | Spool file uploads and read chunks of downloads | Opt-in, with a limited number of buffers |
| Job worker | Run durable deliveries and retries | Separate process in the starter |

A request owns decoded strings returned by a generated binder. Use them synchronously in the handler and service, or copy them into application storage before retaining them. A disconnected peer sets cancellation. The worker's request memory stays valid until it returns, and the reactor releases the pending response at the end of the handoff. [Runtime interfaces](../include/bare.h)

## Why C17?

C17 is the documented and tested baseline for bare. It incorporates defect corrections and clarifications to C11 while retaining the same core programming model. bare uses C features available in C11, including atomics, alignment and static initialization. GCC applies the same defect corrections in its C11 mode and documents the differing `__STDC_VERSION__` values.

The explicit `-std=c17` build flag gives GCC and Clang CI a shared baseline. It has no inherent speed or memory advantage. The overhead you see in the benchmark comes from actual implementation choices such as bounded buffers, worker counts, response handling and the SQLite cache. Linux sockets and POSIX threads are platform dependencies distinct from the ISO C dialect. C11-only builds are outside the current support matrix. [GCC language standards](https://gcc.gnu.org/onlinedocs/gcc/Standards.html) · [Verification workflow](../.github/workflows/verify.yml) · [Performance and memory](performance.md)

## Two ways to run an app

Deploy the standalone application behind Caddy as a least-privilege process. On Linux the musl profiles build a static executable, with files such as the database and runtime secrets provided separately. The optional TLS and outbound networking profile adds HTTPS, SMTP and S3. [Deployment guide](deployment.md)

For a native desktop or CUI application, link `libbare`, start a loopback listener explicitly and keep the host event loop responsive. The host can marshal work back onto its UI thread. Keep app state alive until stop acknowledges completion. [Embedding guide](embedding.md)

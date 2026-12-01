---
name: bare
description: Build and maintain bare C applications, including routes, persistence, authorization, rendering, jobs and Linux embedding. Use the installed bare version's headers, starter and verified commands for implementation.
---

# bare

Framework version `0.1.0-dev`.

Run `make test` from a bare framework checkout. See the [embedding recipe](references/embedding.md) for starting and stopping an instance from a host program.

Keep route access explicit. Use request-owned allocations for borrowed views needed across a handler, and retain application context through successful server stop.

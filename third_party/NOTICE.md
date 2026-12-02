# Dependencies

The [source lock](versions.json) records archive URLs, versions and SHA-256 hashes. Licenses and public domain dedication are in [licenses](licenses). Compiler and container toolchain dependencies are listed in each native static build's `build-packages.txt`.

| Component | Configuration |
| --- | --- |
| libevent 2.1.13-stable | Static core and HTTP/1.1. Small adapter patches provide [connection admission](libevent-connection-hook.patch), [per-route body policy](libevent-request-policy.patch) and [transport ownership after upgrade](libevent-upgrade.patch). |
| wslay 1.1.1 | Static server-side WebSocket framing with bounded message assembly and output managed by bare. The [compatibility patch](wslay-compat.patch) adds explicit C prototypes and accepts registered peer close codes 1012–1014. |
| SQLite 3.54.1 | Amalgamation, multi-thread mode, built-in FTS5, dynamic extension loading and double-quoted string literals disabled, WAL with FULL synchronization. |
| yyjson 0.12.0 | Native C archive, scalar-only typed inputs with a 64 KiB bound. |
| OpenSSL | Distro-provided headers and libraries for native builds. Static Alpine `openssl-dev` and `openssl-libs-static` pinned to 3.5.10-r0. |
| libcurl 8.23.0 | Optional static archive. OpenSSL backend, HTTP(S), SMTP(S), MIME and SigV4. The adapter restricts transfers to HTTPS and SMTPS. |
| htmx 4.0.2 | Embedded ESM browser asset. |
| Tailwind 4.1.18 | Build-time CLI. Its pinned transitive npm dependencies are in the [lockfile](../tools/frontend/package-lock.json). |
| Playwright 1.56.1 | Browser test lane only, including its own [lockfile](../tools/browser/package-lock.json). |
| musl | Alpine 3.23 native static builder. The cross-build helper has a Zig musl target and uses the signed Alpine aarch64 OpenSSL packages. |
| Caddy and OAuth2 Proxy | Separate edge processes. These are deployment integrations and are outside the application binary. |
| Dex, Mailpit and RustFS | Loopback staging services used only by verification. Container digests are pinned in the [live service test](../tools/services_smoke.py). |

To update a source dependency, review upstream release notes, update the archive URL and hash, verify its license, and rebuild from a fresh build directory. Re-run the network, browser, sanitizer and static build gates for affected profiles. For Tailwind or Playwright, update the exact npm version and regenerate the lockfile. Update the pinned Alpine image digest and OpenSSL package revisions together and re-run both architecture checks. The core application reports its compiled versions through `app version --json`.

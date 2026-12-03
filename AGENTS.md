# Working on bare

## Project intent

bare is an embeddable, batteries-included web framework for C. Use `bare` for the tool, `libbare` for the library and `bare_` for public C symbols. The project is MIT licensed at `mattmezza/bare`. The goal is Laravel-like application-building ergonomics with a small, explicit C API, fast edits and low idle and peak memory. Judge a new battery against a real app task and prefer a focused solution that works in the team starter.

- Build for Linux first with C17, GCC and Clang, and GNU Make. C17 keeps the C11 programming model with later defect fixes. The documented standalone static targets are musl linux/amd64 and linux/arm64.
- The CLI defaults to a minimal C project. Team is opt-in. The browser application stack is SQLite, server-rendered HTML, pinned htmx 4 and Tailwind CSS v4 compiled at build time. Keep the API-only profile free of HTML and browser assets. Embed release assets and migrations. Supported deployments are a standalone web process and authenticated loopback embedding, including CUI hosts. For remote access to a desktop app, use a separate least-privilege web process and a narrow authenticated boundary.
- Retain the repo's licensed, pinned dependencies and selectable capabilities. Reuse the patched libevent adapter, SQLite, yyjson, OpenSSL, wslay and optional libcurl where applicable. Broker OIDC keeps identity provider credentials and MFA outside bare. Keep real provider runs separate from credential-free fixtures.

## Follow the shape of the code

- Put the high-level operation at the call site. Use ordinary C, descriptive names, designated initializers, typed options, opaque handles and borrowed `bare_str` values. Put bookkeeping behind the API. State whose memory it is, when it expires, which thread runs each callback and how errors and cancellations work in the public header.
- Keep instances independent. Run short bounded callbacks on the reactor, normal handlers on bounded OS workers, and slow integrations in jobs when possible. Bound queues, buffers and time. Keep the host's state alive through successful stop. Every new runtime allocation or thread needs a reason.
- Declare access on every route. Separate browser sessions from bearer credentials. Derive membership and workspace from trusted server state. Place tenant predicates before pagination. Put default-deny actor, action and resource checks in the shared service used by HTML, JSON and a trusted native host. Verify current permissions inside authorization-sensitive mutations.
- Declare database schema, write inputs and response fields separately. Generate repetitive binders, validators, codecs and OpenAPI from reviewed source. Keep app feature code and tests together, migrations ordered at app level and generated C inside the build directory.
- Use prepared, bound SQL and short transactions. Keep SQLite's documented durability defaults. Enlist a job in the write transaction when delivery follows a committed change. Keep external I/O outside the write transaction and design for job redelivery.
- Reuse the existing driver contracts, middleware and rendering tools before adding a second way to express an operation. Keep test devices and development reload out of production builds. Never commit credentials, live payloads or customer data.

## Find the right layer

| Path | Start here for |
| --- | --- |
| [include](include) | Public C APIs and ownership contracts |
| [src/http](src/http), [src/html](src/html), [src/template](src/template) | Routing, runtime, files, WebSockets and rendering |
| [src/auth](src/auth), [src/codec](src/codec), [src/db](src/db) | Sessions and identity, contracts, SQLite, jobs and migrations |
| [src/io](src/io), [src/telemetry](src/telemetry) | Drivers, caches, integrations, metrics, logs and trace export |
| [starters](starters) | Minimal baseline, REST and Webmaster overlays, and the complete team application |
| [examples](examples), [tests](tests), [tools/browser](tools/browser) | Compiling examples, request and driver fixtures, browser flows |
| [tools](tools), [third_party](third_party), [.github/workflows](.github/workflows) | CLI, reproducible generation, dependency pins, verification and release |
| [docs](docs), [docs_theme](docs_theme), [skills/bare](skills/bare) | User guides, GitHub Pages theme and the bundled versioned agent skill |

## Write docs people can follow

The owner's reference is Laravel's documentation. A reader should be able to find the right page, follow an example in order and understand the outcome without reading framework internals. Keep the [README](README.md) comprehensive and easy to skim and give each site guide one job.

- Organize the site by what the reader wants to do. Lead with the common path and a small example using the public API. Say where to put it, what to run and what success looks like. For contracts, explain which data a request can supply and what the handler gets back before discussing generation.
- Keep the issue tracker and other complete starter walkthroughs in the Examples chapter. Each main guide should stand on its own, using a small C snippet for the feature it explains and linking to a compiling example when available. Put detailed options after the common path. Prefer plain language, short sections and real labels. Keep existing URLs and useful anchors working.
- For site changes, maintain good light and dark contrast, neutral surfaces with restrained accent colors, local Geist and Geist Mono, and the existing depth and responsive behavior. Use meaningful diagrams or media when a concept benefits. Keep social previews, highlighted code and the `llms.txt` and `llms-full.txt` outputs in sync. The `llm.txt` aliases are also published.
- Update the matching guide and the recipe in `skills/bare/` with public API changes. Keep the skill entry point short, its framework version visible and commands runnable from a clean generated app. The repo workflow builds and deploys the site to GitHub Pages. Use the [publishing guide](docs/publishing.md) to verify the output locally.

## Verify, commit and ship

- Start with `make -j4 test`, `make -C starters/team test`, and `bare test --profile api` in a generated app. Use the relevant network, browser, sanitizer, fuzz and static lanes in [Verify](.github/workflows/verify.yml). For an operational change, exercise the real startup or CLI path and cover failure or retry where it matters.
- Run the strict MkDocs build, `python3 tools/check_docs.py build/docs` and `python3 tools/verify-skill.py` for changes to docs or recipes. Use the pinned virtual environment in `build/docs-env` when available.
- Check disk use before parallel builds, reuse ignored outputs where practical and keep large temporary files under `build/tmp` if `/tmp` is tight. Preserve existing work. Commit coherent changes as they pass their checks. Keep binary builds, publication and new release tags distinct. Publish release archives and checksums through GitHub Releases when preparing a verified release.
- Keep latency, throughput, CPU and memory claims tied to recorded workloads, limits and failures. Keep [release notes](docs/release.md) and the [roadmap](docs/roadmap.md) clear about what shipped and which verification still needs deployment credentials or a release run.

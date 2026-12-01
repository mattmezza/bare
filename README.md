# bare

bare is a Linux-first C17 web application framework and embeddable library. The project tool is `bare`. Applications link `libbare`.

This repository is under development. See the [release gates](docs/release.md) for verified scope and remaining work.

```sh
make
make test
BARE_EMBED_TOKEN="$(openssl rand -hex 32)" ./build/embedded
```

The embedded example prints its ephemeral loopback address. Its host loop handles posted actions on the main thread. See the [embedding recipe](skills/bare/references/embedding.md).

## Repository map

- [include](include) contains the public C interfaces.
- [src](src) contains the framework implementation.
- [examples](examples) contains runnable host integrations.
- [starters](starters) contains editable application sources.
- [tests](tests) contains test fixtures.
- [skills/bare](skills/bare/SKILL.md) contains the bundled agent skill.

## Build targets

| Command | Output |
| --- | --- |
| `make` | `build/libbare.a` and `build/embedded` |
| `make test` | In-process dispatch and loopback transport tests |
| `make CC=clang BUILD=build/clang test` | The same targets using Clang |

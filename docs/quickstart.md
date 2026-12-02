# Build and run an application

On Linux, install a C17 compiler, GNU Make 4.3 or newer, CMake, Python 3.12 or newer, patch, binutils, pkg-config and OpenSSL 3 headers. The browser starter also needs Node.js and npm. A first build downloads the pinned dependencies.

From a checkout:

```sh
make -j4 test
export PATH="$PWD/build:$PATH"
bare new issues --starter team
cd issues
bare test
./build/app migrate plan
./build/app migrate apply
bare dev
```

Visit http://127.0.0.1:8080/health/ready for a readiness check. The server prints its actual address on startup. Browser accounts use a configured identity broker. For a short, credential-free API walkthrough, bootstrap a local fixture identity and issue a scoped token in a separate terminal:

```sh
./build/app bootstrap demo Demo https://example.test operator operator@example.test
token=$(./build/app token demo 1)
curl -fsS -H "Authorization: Bearer $token" \
  http://127.0.0.1:8080/api/workspaces/demo/issues
```

Use the generated project's root for commands. The example assumes an empty database whose first user is the operator. See [the identity setup](deployment.md#caddy-and-broker) for a real sign-in.

## Which command does what?

| Command | Use it to |
| --- | --- |
| `bare check` | Validate routes, typed contracts and generated OpenAPI |
| `bare dev` | Rebuild and refresh a local browser after editing |
| `bare test --profile api` | Test the service with the renderer and assets omitted |
| `bare build --profile static` | Build the Linux musl app using Docker |
| `./build/app migrate apply` | Apply app-level SQL and optional compiled data steps |
| `./build/app version --json` | Inspect the compiled application features |

The starter keeps routes, issue services, typed contracts, templates and fixtures editable. Generated C lives in `build/`. The CLI installs its skill at `.agents/skills/bare`.

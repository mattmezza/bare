# Build the static app

In a generated project, run `bare build --profile static` with native Linux Docker available. The result is `build/static/app`. Run its `version --json` command and inspect it with `readelf -l` and `readelf -d`. Provision a writable private database directory, apply migrations and start the app behind the Caddy setup in the [deployment guide](../../../docs/deployment.md). Verify the container with `tools/scratch-smoke.sh` from the framework checkout.

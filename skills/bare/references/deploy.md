# Build the static app

Use `bare dev --watch 'frontend/**/*.js'` to rebuild when project files outside the starter's watched paths change. Add each quoted glob with another `--watch` and declare the inputs in your Makefile. [Development guide](../../../docs/development.md)

Use `tools/embed.py build/browser.gen.c --assets build/app.js assets/icon.png` to package a custom browser build as a named table for `bare_asset_reply()`. [Asset embedding](../../../docs/html.md#serve-css-and-scripts)

In a generated project, run `bare build --profile static` with native Linux Docker available. The result is `build/static/app`. Run its `version --json` command and inspect it with `readelf -l` and `readelf -d`. Provision a writable private database directory, apply migrations and start the app behind the Caddy setup in the [deployment guide](../../../docs/deployment.md). Verify the container with `tools/scratch-smoke.sh` from the framework checkout. Behind a proxy, set `trusted_proxies` in the server options so `bare_request_client_ip()` and the default rate-limit key use the `X-Forwarded-For` client. [Proxy recipes](../../../docs/deployment.md#client-addresses-behind-a-proxy)

# Deployment

Use an isolated Linux service account and a local writable SQLite directory. Run a desktop host's public web process separately. If the web process requires desktop operations, define an authenticated local IPC boundary limited to those operations.

## Bare Linux host

This example runs the team application. For a smaller starting point, choose a [starter](quickstart.md#choose-a-starter) that fits your app.

```sh
make
export PATH="$PWD/build:$PATH"
bare new fieldnotes --starter team
cd fieldnotes
bare build --profile static
install -d -m 700 data mail
export BARE_DB="$PWD/data/app.db"
export BARE_MAIL_DIR="$PWD/mail"
./build/static/app migrate plan
./build/static/app migrate apply
./build/static/app version --json
./build/static/app serve
```

The default listener is `127.0.0.1:8080`. Configure `BARE_HOST` as the exact Host the proxy forwards and `BARE_ORIGIN` as the external HTTPS origin. Preserve the HTTPS origin for browser writes. Configure secrets in the service environment using your deployment secret manager. Use Caddy for TLS termination in the default profile. Read the [release gates](release.md) for profile coverage.

### Client addresses behind a proxy

Behind a reverse proxy, every connection comes from the proxy's address. To see the visitor's address in rate limits and logs, list the proxy addresses in the server options.

```c
bare_server_options options = {
    .exposure = BARE_STANDALONE,
    .trusted_proxies = "127.0.0.1,::1",
};
```

`bare_request_client_ip()` then returns the rightmost `X-Forwarded-For` address that isn't a trusted proxy. Requests from any other peer keep their own address, so a client can't choose its bucket by sending the header directly. A request with two `X-Forwarded-For` headers gets 400. `bare_request_peer()` still returns the immediate peer. List numeric addresses only, at most 16. Startup fails with `BARE_INVALID` for a host name or range.

Caddy's `reverse_proxy` sets `X-Forwarded-For` for you. It replaces any value a client sent unless that client is in Caddy's own `trusted_proxies`, so a single Caddy hop needs no extra configuration. With nginx, overwrite the header with the connecting address.

```nginx
location / {
    proxy_pass http://127.0.0.1:8080;
    proxy_set_header Host $host;
    proxy_set_header X-Forwarded-For $remote_addr;
}
```

Use `$proxy_add_x_forwarded_for` instead only when nginx itself sits behind another trusted proxy, and list that proxy too.

## Caddy and broker

Use a dedicated OAuth2 Proxy instance with the generic `oidc` provider and a registered redirect URI `https://app.example.com/oauth2/callback`. For Google use the issuer `https://accounts.google.com`. For a standards-compliant broker use its verified issuer and discovery URL. If evaluating Humux, first confirm it provides discovery and signed ID tokens with stable subject, verified email and nonce checks.

Configure S256 PKCE, an explicit issuer, audience, secure encrypted cookies, and nonce verification. Set `oidc_insecure_skip_nonce=false` by using the broker's documented `--insecure-oidc-skip-nonce=false` flag. Set `--set-xauthrequest=true` and confirm the pinned broker maps `X-Auth-Request-User` to OIDC `sub`, and `X-Auth-Request-Email` to verified `email`. Do this before allowing invitation provisioning. Keep issuer verification enabled. Use a cookie lifetime suitable for the organization's sign-in policy. OAuth2 Proxy manages its own provider callback, state, token and nonce validation. bare's adapter trusts the broker over the configured local proxy hop.

Set `BARE_OIDC_ISSUER`, `BARE_BROKER_KEY` (at least 32 random characters), `BARE_HOST=app.example.com` and `BARE_ORIGIN=https://app.example.com` for the app. Set the same broker key in Caddy's environment.

Use the repository [Caddyfile](../config/Caddyfile) with Caddy 2.11.9 and OAuth2 Proxy 7.15.6. Set `BARE_EDGE_HOST` to the public host. The two upstreams default to loopback.

Bootstrap a workspace with the operator command `app bootstrap SLUG NAME ISSUER SUBJECT EMAIL`. Create a one-time code with `app invite WORKSPACE EMAIL member` and deliver it to the invitee through your usual channel. Browser login and logout use local, revocable sessions. The workspace role is re-read in the resource transaction. API requests instead use a workspace-bound bearer credential from `app token WORKSPACE USER_ID`; the starter issues credentials for 24 hours.

### Rotate and revoke an API credential

The current starter can list a user's active credentials in one workspace. The first column is a stable token ID and the second is the expiry as Unix time. Use the ID from the listing to revoke the token. To rotate a token, issue its replacement, update the caller, then revoke the old ID.

```sh
./build/app tokens list demo 1
./build/app tokens revoke demo 1 "$token_id"
```

The raw bearer is printed once by `app token`. A revoked token fails the next authorization check with 401. A request already authorized can finish. Removing a member revokes that user's API credentials for the workspace in the same transaction, so accepting a new invitation cannot reactivate the old credentials. Apply the current starter's migrations before using these commands.

Credentialed lane: complete a Google login and a broker login, including a new invitation and an existing account. Verify the issuer, stable subject and verified email reaching the app. Exercise altered state, replayed callback, wrong audience, expired token, a common-email different subject, and direct requests with forged identity headers. Use the provider/broker logs for callback failures and the app response for local decisions. The repository runs local fixture tests for app-side behavior. This lane requires a configured broker, DNS, TLS and provider credentials.

See the edge configuration and authentication directives. [OAuth2 Proxy configuration](https://oauth2-proxy.github.io/oauth2-proxy/configuration/overview/) · [Caddy forward authentication](https://caddyserver.com/docs/caddyfile/directives/forward_auth)

### Link an additional identity

Enable `BARE_ACCOUNT_LINK=1` after configuring a second OAuth2 Proxy instance on `BARE_LINK_UPSTREAM` (default `127.0.0.1:4181`). Use a different cookie name and secret from the login broker, the same issuer, and the same PKCE and nonce checks. Register the additional redirect URI `https://app.example.com/oauth2-link/callback`. Use `--proxy-prefix=/oauth2-link`, `--prompt=login` and `--set-authorization-header=true` for this instance. Use an identity provider that issues a verified `auth_time` claim after reauthentication. Start the flow from the Account page of an already signed-in user.

Caddy strips client identity assertions and forwards the verified identity and ID token from the private broker hop only on the linking routes. The app checks agreement with the signed claims and accepts a verified authentication no more than two minutes old. The confirmation form must match the verified subject, and carries the current session's CSRF token. Successful linking consumes the current local session and creates the replacement in the same SQLite transaction. Test those checks against the signed fixture using `python3 tools/oidc_smoke.py APP OAUTH2_PROXY CADDY`. Verify the additional provider's `auth_time` behavior in the credentialed lane before enabling the feature there.

The `prompt=login` recipe is verified with Dex. Google documents `select_account` for account choice and requires a separate essential `auth_time` claim request and client-side enablement. Account selection alone does not establish fresh authentication. Keep linking disabled for a Google deployment until its broker passes the fresh-claim checks with the configured client. [Google OIDC reference](https://developers.google.com/identity/openid-connect/reference)

For an app with its own user model, `bare_session.h` provides ticket generation, lookup, revocation and CSRF comparison in SQLite transactions. The session schema only requires a user ID. The app chooses its provisioning policy and optional workspace module. [Session API](../include/bare_session.h)

## Scratch image

Use the scratch Dockerfile with `build/static/` as the context. Mount a volume owned by UID/GID 65532 at `/data` and apply the migration as that user. Set `BARE_HOST` and `BARE_ORIGIN` at runtime. Put the backend on a private network with Caddy. Keep the root filesystem read-only and give the process access only to its own data. For the optional networking profile, mount a verified CA bundle at runtime. [Scratch Dockerfile](../tools/Dockerfile.scratch)

## Restore a pre-migration snapshot

Run `app backup /private/path/before.db` while the service is live, and confirm the file opens and returns the expected migration status. Stop the server and worker before a destructive operation. To restore, create a new private data directory, copy the backup to a fresh database filename, and point `BARE_DB` at that restored file. Use the application version that matches the restored ledger. Run `app migrate status` before starting the matching server and worker. Preserve the original database and its sidecars for recovery. The integration tests open and upgrade a pre-migration snapshot.

## Optional direct HTTPS and external drivers

Build the optional libevent TLS transport and trimmed OpenSSL-based libcurl adapters with these commands from the checkout.

```sh
make -C starters/team TLS=1 NETWORK=1 BUILD="$PWD/build/network/team" BARE_LIB_DIR="$PWD/build/network/lib" test
make TLS=1 NETWORK=1 BUILD="$PWD/build/network/lib" network-probe
python3 tools/tls_smoke.py build/network/team/app build/network/lib/network-probe
```

Set `BARE_TLS_CERT` to a PEM certificate chain and `BARE_TLS_KEY` to its matching private key before starting a TLS-enabled app. Provision and rotate those files as part of service deployment. `BARE_HOST` and `BARE_ORIGIN` must match the name and HTTPS origin clients use. The direct listener speaks HTTP/1.1. Use Caddy for public HTTP/2 and HTTP/3.

For the static optional profile, set `BARE_STATIC_TLS=1 BARE_STATIC_NETWORK=1 BARE_STATIC_SUFFIX=-network` and run `bare build --profile static`. Mount a runtime CA bundle at `/etc/ssl/certs/ca-certificates.crt` or pass the CA path in a driver configuration. The optional I/O adapters should run in the separate worker or other bounded integration capacity. Their operations are synchronous and honor request cancellation when supplied.

From the framework checkout, `tools/scratch-network-smoke.sh` tests the static TLS listener and runs the static HTTPS client, SMTP and S3 probes as UID 65532 in a read-only `scratch` container. [Application HTTPS client](http-client.md)

The credentialed SMTP test uses `build/network/lib/network-probe smtp` with `BARE_TEST_SMTP` (an `smtps://` or mandatory-STARTTLS `smtp://` endpoint), `BARE_TEST_FROM`, `BARE_TEST_TO` and, where required, `BARE_TEST_USER`, `BARE_TEST_PASSWORD` and `BARE_TEST_CA`. Verify the named test recipient receives the message. The S3 command is `build/network/lib/network-probe s3`. Set `BARE_TEST_S3` to an `https://` disposable bucket endpoint, with a scoped test access key and secret via `BARE_TEST_USER` and `BARE_TEST_PASSWORD`. The probe writes and reads `bare-driver-probe` in `us-east-1`. Use a dedicated test bucket and remove the test object after the run.

Set a 64-character lowercase hex `BARE_METRICS_KEY` for the distinct bearer credential on `/metrics`. Give it to the monitoring service. Health routes expose a short status. Structured request logs include request ID, registered route pattern, method, status and stage durations. When sampled, HTTP and worker logs also carry trace and span IDs. They omit concrete URLs, body data and credentials. [Observability setup](observability.md)

## Use SMTP and S3 in a generated app

Run `bare build --network` for a native build or `bare build --profile static --network` for a static build. Supply the same driver settings to the server and `app worker`. Keep secrets in the service environment. Apply pending migrations before switching on the new features.

| Feature | Settings |
| --- | --- |
| Invitation email | Set `BARE_MAIL_DRIVER=capture` for a private local inbox in `BARE_MAIL_DIR`, or `BARE_MAIL_DRIVER=smtp` for real delivery. Set `BARE_MAIL_FROM`, `BARE_ORIGIN`, and `BARE_INVITE_MAIL_KEY` from `openssl rand -hex 32`. Keep the same key across the server and worker until outstanding invitations expire or are delivered. The default `off` retains manual invitations. |
| Provider SMTP | Set `BARE_SMTP_ENDPOINT` to `smtps://mail.example.test:465` for implicit TLS or `smtp://mail.example.test:587` for mandatory STARTTLS. Use the provider's `BARE_SMTP_USERNAME` and `BARE_SMTP_PASSWORD`. Set `BARE_SMTP_CA` when using a private CA. SMTP mode requires an HTTPS `BARE_ORIGIN`. |
| Workspace files | Set `BARE_S3_ENDPOINT` to the HTTPS bucket base, `BARE_S3_ACCESS_KEY`, `BARE_S3_SECRET_KEY`, `BARE_S3_REGION` (default `us-east-1`) and `BARE_UPLOAD_DIR` to an existing private writable volume. Use `BARE_S3_CA` for a private CA. Give the app object read, write and delete permissions. Leave `BARE_FILE_DIR` configured to keep serving pre-existing local files. |

Invitations and their mail jobs commit together. The email contains the normal sign-in URL and one-time code. The queue keeps a nonce and digest and the worker derives the code using the runtime secret. The capture inbox contains actual codes and must stay private. SMTP delivery is at least once, so a retry after the relay accepted a message can send a duplicate. The invitation code still works a single time.

Invitation email includes both HTML and plain text in the locale saved with the job. Use the offline preview to review copy and layout before enabling delivery. [Email templates and previews](email.md)

New uploads use S3 when configured. The app authorizes each request in SQLite and stores the backend with the file record. Downloads use bounded disk spooling to preserve range responses. Allow room for the eight MiB file limit and concurrent transfers. The worker retries remote deletions and cleans up interrupted uploads. Keep the same bucket available until its objects and pending cleanup jobs have been drained or migrated.

Run `bare doctor` from the generated project or `./app doctor` on the deployed binary. Add `--probe` to authenticate to SMTP without sending mail and to put, read and delete a randomly named `bare-doctor-*` object in the configured bucket. Set a short lifecycle rule for that prefix to catch interrupted probes. See the browser verification below for the separate OIDC test.

## Verify live integrations

The [verification workflow](../.github/workflows/verify.yml) runs a live service lane on Linux with disposable Dex, Mailpit, and RustFS containers. It drives OIDC sign-in and a second fresh sign-in followed by linking, reads a delivered SMTPS message in the Mailpit inbox, and verifies a signed PUT and GET against a private RustFS bucket. It also checks an SMTP invitation through the app worker over mandatory STARTTLS, follows that email through OIDC sign-in, and exercises scoped S3 uploads, downloads and durable deletion through app routes. The script generates test credentials and a temporary certificate. It binds the services to loopback and removes them after the run. [Service test](../tools/services_smoke.py)

```sh
python3 tools/services_smoke.py build/network/team/app build/network/lib/network-probe \
  build/edge/oauth2-proxy build/edge/caddy
```

The local command uses Linux Docker, `mkpasswd` from the Debian/Ubuntu `whois` package, curl, OpenSSL, and the same Caddy and OAuth2 Proxy versions as CI. Build the optional network profile before running it.

For deployment-specific verification, use a staging workspace, a dedicated test mailbox and a private test bucket. Record the app revision, profile, integration type, and result. Keep credentials, cookies and subject identifiers out of the evidence you publish.

For a real OIDC provider, register both broker clients if you enable account linking. Use the normal callback and the separate fresh-verification callback described above. Sign in as a test user, accept one invitation, and make an authenticated workspace edit. Try using the consumed invitation from another account. In **Account → Verify another identity**, complete fresh verification with an unlinked test identity, then sign out and sign in using that new identity. Confirm that it opens the same account and that another workspace remains unavailable. Use the signed local fixture for replay and invalid callback cases.

Run the [credentialed integration workflow](../.github/workflows/integrations.yml) on `main` to exercise a public-CA SMTP relay or S3 endpoint. Configure the `bare-integration` environment with the secrets for the selected driver. Give the S3 test bucket a lifecycle rule for keys beginning with `bare-driver-probe-` or remove the reported object after verification.

| Driver | Environment secrets | Optional variable |
| --- | --- | --- |
| S3 | `BARE_S3_ENDPOINT`, `BARE_S3_ACCESS_KEY`, `BARE_S3_SECRET_KEY` | `BARE_S3_REGION` (defaults to `us-east-1`) |
| SMTP | `BARE_SMTP_ENDPOINT`, `BARE_SMTP_USERNAME`, `BARE_SMTP_PASSWORD`, `BARE_SMTP_FROM`, `BARE_SMTP_TO` | |

```sh
gh workflow run integrations.yml -f driver=s3
gh workflow run integrations.yml -f driver=smtp
```

S3 success means the adapter wrote an object and read back the same bytes. SMTP success means the relay accepted the test message. Verify delivery in the designated mailbox. For local private-CA checks, use the commands in [Optional direct HTTPS and external drivers](#optional-direct-https-and-external-drivers). The S3 probe also accepts `BARE_TEST_S3_REGION` and `BARE_TEST_S3_KEY` locally.

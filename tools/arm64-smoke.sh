#!/usr/bin/env bash
set -euo pipefail
framework=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
output=$(cd -- "${1:-$framework/starters/team/build/static-arm64}" && pwd)
docker run --rm --platform linux/amd64 --mount "type=bind,src=$output,dst=/artifact,readonly" alpine:3.23 sh -ec '
    apk add --no-cache qemu-aarch64 curl su-exec >/dev/null
    mkdir -m 700 /data
    chown 65532:65532 /data
    export BARE_DB=/data/app.db BARE_LOG_REQUESTS=0
    app() { su-exec 65532:65532 qemu-aarch64 /artifact/app "$@"; }
    app migrate apply
    app bootstrap acme Acme https://fixture.invalid owner owner@example.test
    token=$(app token acme 1)
    su-exec 65532:65532 qemu-aarch64 /artifact/app serve &
    server=$!
    trap "kill $server; wait $server" EXIT
    curl --max-time 4 --retry 8 --retry-connrefused -fsS http://127.0.0.1:8080/health/ready
    curl --max-time 4 -fsS -H "Authorization: Bearer $token" -H "Origin: http://127.0.0.1:8080" \
        -H "Content-Type: application/json" -d "{\"issue_id\":\"arm\",\"title\":\"ARM SQLite\"}" \
        http://127.0.0.1:8080/api/workspaces/acme/issues
    etag=$(curl --max-time 4 -fsS -D - -o /dev/null -H "Authorization: Bearer $token" \
        http://127.0.0.1:8080/api/workspaces/acme/issues/arm | tr -d "\r" | sed -n "s/^[Ee][Tt][Aa][Gg]: //p")
    curl --max-time 4 -fsS -X PATCH -H "If-Match: $etag" -H "Authorization: Bearer $token" -H "Origin: http://127.0.0.1:8080" \
        -H "Content-Type: application/json" -d "{\"title\":\"ARM write verified\"}" \
        http://127.0.0.1:8080/api/workspaces/acme/issues/arm
    printf "\n"
    app version --json
'
docker run --rm --platform linux/amd64 --mount "type=bind,src=$output,dst=/artifact,readonly" alpine:3.23 \
    sh -ec 'apk add --no-cache qemu-aarch64 >/dev/null && qemu-aarch64 /artifact/app version --json' \
    > "$output/versions.json"
printf '\narm64 emulated socket and SQLite smoke passed\n'

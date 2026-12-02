#!/usr/bin/env bash
set -euo pipefail
framework=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
output=$(cd -- "${1:-$framework/starters/team/build/static}" && pwd)
architecture=$(uname -m)
case "$architecture" in
    x86_64) label=amd64 ;;
    aarch64) label=arm64 ;;
    *) printf 'Unsupported test architecture %s\n' "$architecture" >&2; exit 2 ;;
esac
tag="bare-preview:scratch-$label"
DOCKER_BUILDKIT=0 docker build -f "$framework/tools/Dockerfile.scratch" -t "$tag" "$output"
volume=$(docker volume create)
container=
cleanup() {
    if [[ -n "$container" ]]; then docker rm -f "$container" >/dev/null; fi
    docker volume rm "$volume" >/dev/null
}
trap cleanup EXIT
docker run --rm --mount "type=volume,src=$volume,dst=/data,volume-nocopy" bare-builder:alpine-3.23-0.1.0-dev \
    sh -ec 'chown 65532:65532 /data && install -d -m 700 -o 65532 -g 65532 /data/exports /data/mail'
docker run --rm --mount "type=volume,src=$volume,dst=/data,volume-nocopy" "$tag" migrate apply
docker run --rm --mount "type=volume,src=$volume,dst=/data,volume-nocopy" "$tag" bootstrap acme Acme https://fixture.invalid owner owner@example.test
token=$(docker run --rm --mount "type=volume,src=$volume,dst=/data,volume-nocopy" "$tag" token acme 1)
metrics_key=$(openssl rand -hex 32)
container=$(docker run -d --mount "type=volume,src=$volume,dst=/data,volume-nocopy" --read-only --cap-drop=ALL --security-opt=no-new-privileges \
    -p 127.0.0.1::8080 -e BARE_HOST=bare.test -e BARE_ORIGIN=https://bare.test -e BARE_METRICS_KEY="$metrics_key" "$tag")
address=$(docker port "$container" 8080/tcp)
url="http://$address"
curl --max-time 3 --retry 10 --retry-connrefused -fsS -H 'Host: bare.test' "$url/health/ready"
curl --max-time 3 -fsS -H 'Host: bare.test' -H "Authorization: Bearer $token" \
    -H 'Content-Type: application/json' -d '{"issue_id":"scratch","title":"SQLite in scratch"}' \
    "$url/api/workspaces/acme/issues"
curl --max-time 3 -fsS -H 'Host: bare.test' -H "Authorization: Bearer $token" \
    "$url/api/workspaces/acme/issues/scratch"
curl --max-time 3 -fsS -H 'Host: bare.test' -H "Authorization: Bearer $token" \
    "$url/api/workspaces/acme/issues?q=SQLite" | grep -F '"issue_id":"scratch"'
test "$(curl --max-time 3 -s -o /dev/null -w '%{http_code}' -H 'Host: bare.test' "$url/metrics")" = 401
curl --max-time 3 -fsS -H 'Host: bare.test' -H "Authorization: Bearer $metrics_key" "$url/metrics" |
    grep '^bare_http_duration_seconds_count{stage="queue"} [1-9]'
scratch_command() {
    docker run --rm --read-only --cap-drop=ALL --mount "type=volume,src=$volume,dst=/data,volume-nocopy" \
        -e BARE_HOST=bare.test -e BARE_ORIGIN=https://bare.test "$tag" "$@"
}
archive=$(scratch_command export request acme 1)
scratch_command doctor | grep -x 'database ok'
scratch_command audit acme token.issued | grep -F 'token.issued'
docker run --rm --read-only --cap-drop=ALL --mount "type=volume,src=$volume,dst=/data,volume-nocopy" \
    -e BARE_SCHEDULE_RETENTION=1 "$tag" schedule tick
scratch_command schedule status | grep '^nightly-retention'
scratch_command worker --once
scratch_command worker --once
scratch_command export read "$archive" 1 | grep -F '"issue_id":"scratch"'
docker logs "$container" 2>&1 | grep '"event":"http.request.completed".*"route":"/api/workspaces/{workspace_id}/issues"'
test "$(curl --max-time 3 -s -o /dev/null -w '%{http_code}' -H 'Host: bare.test' "$url/__bare/events")" = 404
test "$(curl --max-time 3 -s -o /dev/null -w '%{http_code}' -H 'Host: bare.test' \
    -H 'X-Test-Identity: invitee' "$url/auth/confirm")" = 303
scratch_command version --json
printf '\nscratch %s smoke passed\n' "$label"

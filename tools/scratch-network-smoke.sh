#!/usr/bin/env bash
set -euo pipefail
framework=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)

if [[ ${1:-} == http || ${1:-} == public || ${1:-} == s3 || ${1:-} == smtp || ${1:-} == smtp-inline || ${1:-} == webhook ]]; then
    certificates=()
    if [[ -n ${BARE_TEST_CA:-} ]]; then
        certificates=(--mount "type=bind,src=$BARE_TEST_CA,dst=/ca.pem,readonly" -e BARE_TEST_CA=/ca.pem)
    fi
    exec docker run --rm --network host --read-only --cap-drop ALL --security-opt no-new-privileges \
        "${certificates[@]}" -e BARE_TEST_USER -e BARE_TEST_PASSWORD -e BARE_TEST_S3 \
        -e BARE_TEST_S3_REGION -e BARE_TEST_S3_KEY -e BARE_TEST_HTTP -e BARE_TEST_PUBLIC_HTTP -e BARE_TEST_PUBLIC_HTTPS \
        -e BARE_TEST_SMTP -e BARE_TEST_FROM -e BARE_TEST_TO "${BARE_PROBE_IMAGE:?}" "$1"
fi

output=$(cd -- "${1:-$framework/starters/team/build/static-network}" && pwd)
export BARE_PROBE_IMAGE=bare-preview:scratch-network
DOCKER_BUILDKIT=0 docker build -t "$BARE_PROBE_IMAGE" -f - "$output" <<'DOCKERFILE'
FROM scratch
COPY network-probe /probe
USER 65532:65532
ENTRYPOINT ["/probe"]
DOCKERFILE
python3 "$framework/tools/tls_smoke.py" "$output/app" "$framework/tools/scratch-network-smoke.sh"

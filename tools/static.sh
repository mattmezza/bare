#!/usr/bin/env bash
set -euo pipefail
framework=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
project=$(cd -- "${1:-$framework/starters/team}" && pwd)
output="$project/build/static${BARE_STATIC_SUFFIX:-}"
tls="${BARE_STATIC_TLS:-0}"
network="${BARE_STATIC_NETWORK:-0}"
images="${BARE_STATIC_IMAGES:-0}"
mkdir -p "$output"
builder=bare-builder:alpine-3.23-0.1.0-dev
if [ "$images" = 1 ]; then builder+=-images; fi
if ! docker image inspect "$builder" >/dev/null 2>&1; then
    DOCKER_BUILDKIT=0 docker build --build-arg BARE_IMAGES="$images" -t "$builder" -f "$framework/tools/Dockerfile.builder" "$framework/tools"
fi
docker run --rm --user "$(id -u):$(id -g)" \
    --mount "type=bind,src=$framework,dst=/framework,readonly" \
    --mount "type=bind,src=$project,dst=/project,readonly" \
    --mount "type=bind,src=$output,dst=/output" \
    -e npm_config_cache=/tmp/npm-cache -e TLS="$tls" -e NETWORK="$network" -e IMAGES="$images" "$builder" sh -euxc '
    mkdir -p /tmp/bare /tmp/app
    tar -C /framework --exclude=node_modules -cf - Makefile include src tests tools third_party | tar -C /tmp/bare -xf -
    tar -C /project --exclude=build --exclude=.git --exclude=.agents --exclude="*.db*" \
        --exclude=mail --exclude=files --exclude=data --exclude=./exports -cf - . | tar -C /tmp/app -xf -
    cd /tmp/app
    make -j4 BARE_HOME=/tmp/bare BUILD=/tmp/build PROFILE=static DEV=0 TESTING=0 \
        TLS="$TLS" NETWORK="$NETWORK" IMAGES="$IMAGES" LDFLAGS=-static TLS_LIBS="/usr/lib/libssl.a" \
        CRYPTO_LIBS="/usr/lib/libcrypto.a -ldl" CFLAGS="-O2 -g0" test
    app=/tmp/build/app
    file "$app"
    if readelf -l "$app" | grep -q INTERP || readelf -d "$app" | grep -q NEEDED; then
        exit 1
    fi
    cp "$app" /output/app.new
    strip --strip-unneeded /output/app.new
    if [ "$NETWORK" = 1 ]; then
        make -C /tmp/bare -j4 BUILD=/tmp/build/libbare PROFILE=static TLS="$TLS" NETWORK=1 LDFLAGS=-static \
            TLS_LIBS="/usr/lib/libssl.a" CRYPTO_LIBS="/usr/lib/libcrypto.a -ldl" CFLAGS="-O2 -g0" network-probe
        cp /tmp/build/libbare/network-probe /output/network-probe
        strip --strip-unneeded /output/network-probe
    fi
    mv /output/app.new /output/app
    "$app" version --json > /output/versions.json
    apk list --installed > /output/build-packages.txt
'
printf '%s\n' "$output/app"

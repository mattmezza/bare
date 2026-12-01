#!/usr/bin/env bash
set -euo pipefail
framework=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
project=$(cd -- "${1:-$framework/starters/team}" && pwd)
target="$framework/build/arm64"
output="$project/build/static-arm64"
alpine=alpine@sha256:469c9ea410b9215eaee7976ba6c0639039b444be8e5d638f7abbada189971eb2
mkdir -p "$target"/{keys,packages,sysroot} "$output"
if [[ ! -f "$target/packages/openssl-libs-static-3.5.10-r0.apk" ]]; then
    docker pull --platform linux/arm64 "$alpine"
    image=$(docker create --platform linux/arm64 "$alpine" /bin/true)
    trap 'docker rm "$image" >/dev/null' EXIT
    docker cp "$image:/etc/apk/keys/." "$target/keys"
    docker run --rm --platform linux/amd64 -v "$target:/cross" "$alpine" sh -ec '
        apk --arch aarch64 --keys-dir /cross/keys update
        apk --arch aarch64 --keys-dir /cross/keys fetch -o /cross/packages openssl-dev openssl-libs-static
    '
fi
for package in openssl-dev openssl-libs-static; do
    tar --warning=no-unknown-keyword -xf "$target/packages/$package-3.5.10-r0.apk" -C "$target/sysroot" usr
done
cat > "$target/zig-cc" <<'WRAPPER'
#!/bin/sh
exec zig cc -target aarch64-linux-musl "$@"
WRAPPER
chmod +x "$target/zig-cc"
BARE_EVENT_TARGET_ARCH=aarch64 make -C "$project" -j8 \
    BARE_HOME="$framework" BUILD="$target/app" PROFILE=static DEV=0 TESTING=0 \
    CC="$target/zig-cc" CFLAGS="-O2 -g0" CPPFLAGS="-I$target/sysroot/usr/include" \
    LDFLAGS=-static CRYPTO_LIBS="$target/sysroot/usr/lib/libcrypto.a -ldl" all
cp "$target/app/app" "$output/app"
if command -v llvm-strip >/dev/null 2>&1; then
    llvm-strip --strip-unneeded "$output/app"
elif command -v eu-strip >/dev/null 2>&1; then
    eu-strip "$output/app"
fi
{
    zig version
    sha256sum "$target"/packages/*.apk
} > "$output/build-packages.txt"
readelf -h "$output/app" | grep AArch64
if readelf -l "$output/app" | grep -q INTERP || readelf -d "$output/app" | grep -q NEEDED; then exit 1; fi
printf '%s\n' "$output/app"

#!/usr/bin/env bash
set -euo pipefail
framework=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
cd "$framework"
version=$(./tools/bare.py --version)
version=${version#bare }
name="bare-$version"
mkdir -p dist
revision=$(git rev-parse HEAD)
epoch=$(git show -s --format=%ct HEAD)
git archive --prefix="$name/" HEAD | gzip -n > "dist/$name-source.tar.gz"

for item in amd64:static arm64:static-arm64 amd64-network:static-network; do
    machine=${item%%:*}
    starting=${item#*:}
    location="$framework/starters/team/build/$starting"
    stage="$framework/build/release/$name-linux-$machine"
    install -d "$stage"
    install -m 0755 "$location/app" "$stage/app"
    install -m 0644 "$framework/tools/Dockerfile.scratch" "$stage/Dockerfile"
    install -m 0644 "$framework/docs/release.md" "$stage/RELEASE.md"
    install -m 0644 "$framework/docs/deployment.md" "$stage/DEPLOYMENT.md"
    if [[ -f "$location/versions.json" ]]; then
        install -m 0644 "$location/versions.json" "$stage/versions.json"
    fi
    if [[ -f "$location/build-packages.txt" ]]; then
        install -m 0644 "$location/build-packages.txt" "$stage/build-packages.txt"
    fi
    cp -R "$framework/skills" "$framework/third_party" "$stage/"
    # Preserve the canonical references linked from the distributed skill.
    install -d "$stage/starters" "$stage/examples/embedded" "$stage/docs" "$stage/tools" "$stage/config"
    git archive HEAD starters/team examples/embedded docs tools config | tar -x -C "$stage"
    printf '%s\n' "$revision" > "$stage/SOURCE-REVISION"
    find "$stage" -type f -print0 | xargs -0 touch -d "@$epoch"
    tar --sort=name --owner=0 --group=0 --numeric-owner --mtime="@$epoch" \
        -C "$(dirname -- "$stage")" -cf - "$(basename -- "$stage")" | gzip -n \
        > "dist/$name-linux-$machine.tar.gz"
done

(
    cd dist
    sha256sum "$name"-*.tar.gz > SHA256SUMS
)

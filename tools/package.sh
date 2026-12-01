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
    if [[ $machine == amd64-network ]]; then
        install -m 0755 "$location/network-probe" "$stage/network-probe"
    fi
    install -m 0644 "$framework/tools/Dockerfile.scratch" "$stage/Dockerfile"
    install -m 0644 "$location/versions.json" "$stage/versions.json"
    install -m 0644 "$location/build-packages.txt" "$stage/build-packages.txt"
    # Preserve the canonical references linked from the distributed skill.
    git archive HEAD skills third_party starters/team examples/embedded docs tools config | tar -x -C "$stage"
    printf '%s\n' "$revision" > "$stage/SOURCE-REVISION"
    find "$stage" -type f -print0 | xargs -0 touch -d "@$epoch"
    tar --sort=name --owner=0 --group=0 --numeric-owner --mtime="@$epoch" \
        -C "$(dirname -- "$stage")" -cf - "$(basename -- "$stage")" | gzip -n \
        > "dist/$name-linux-$machine.tar.gz"
done

(
    cd dist
    files=("$name"-*.tar.gz)
    for evidence in benchmark.json agent-exercise.patch; do
        if [[ -f $evidence ]]; then files+=("$evidence"); fi
    done
    sha256sum "${files[@]}" > SHA256SUMS
)

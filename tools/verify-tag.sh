#!/usr/bin/env bash
set -euo pipefail

version=$(./tools/bare.py --version)
version=${version#bare }
if [[ ! ${TAG:-} =~ ^v[0-9]+\.[0-9]+\.[0-9]+(-[0-9A-Za-z.-]+)?$ || $TAG != "v$version" ]]; then
    printf 'Release tag %s does not match bare version %s\n' "${TAG:-<unset>}" "$version" >&2
    exit 1
fi
if [[ $(git rev-parse --verify "refs/tags/$TAG^{commit}") != "$(git rev-parse HEAD)" ]]; then
    printf '%s does not point to the checked-out revision\n' "$TAG" >&2
    exit 1
fi

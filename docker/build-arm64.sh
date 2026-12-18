#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
[[ $(uname -m) == x86_64 && $# == 1 && -f $1 ]] || { echo "Run on Linux x86_64 with the matching Linux-x64 ZIP (absolute path)." >&2; exit 1; }
scratch=$(mktemp -d)
trap 'rm -f -- "$scratch/source.tar" "$scratch/x.zip"; rmdir "$scratch"' EXIT
git diff --quiet HEAD -- docker src scripts cmake third_party CMakeLists.txt vcpkg.json || { echo "Commit build changes first." >&2; exit 1; }
git archive --prefix=src/ HEAD > "$scratch/source.tar"
cp "$1" "$scratch/x.zip"
mkdir -p docker/dist
docker run --rm --platform linux/amd64 -v "$scratch:/input:ro" -v "$PWD/docker/dist:/output" \
    -e JOBS="${JOBS:-6}" -i ubuntu:24.04 bash -s < docker/arm64/build.sh

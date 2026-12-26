#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p upstream .local
while read -r name url sha; do
    # The survey also pins reference-only projects, including a large PCB tree.
    case "$name" in
        ExpressLRS|ExpressLRS-Hardware|elrs3|esp-sdr|esp32-sdr-trx|grin_fly_sky)
            [[ ${1:-} == --references ]] || continue ;;
    esac
    path="upstream/$name"
    if [[ ! -d "$path/.git" ]]; then
        git init -q "$path"
        git -C "$path" remote add origin "$url"
    fi
    if ! git -C "$path" rev-parse --verify HEAD >/dev/null 2>&1; then
        git -C "$path" fetch --depth 1 origin "$sha"
        git -C "$path" checkout --detach FETCH_HEAD
    fi
    actual=$(git -C "$path" rev-parse HEAD)
    if [[ "$actual" != "$sha" ]] || ! git -C "$path" diff --quiet HEAD --; then
        echo "Expected clean $name $sha, found $actual. Move the local copy aside before fetching." >&2
        exit 1
    fi
done <sources.lock
git -C upstream/esp-idf submodule update --init --recursive --depth 1

#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Build and run the standalone long-duration 250 Hz ExpressLRS 4.x normal Wide
# reliability test in a temporary directory. No devices or repo artifacts.
set -euo pipefail
cd "$(dirname "$0")/.."

sanitize=false
case "${1:-}" in
    '') ;;
    --sanitize) sanitize=true ;;
    *) echo "usage: scripts/long_uid.sh [--sanitize]" >&2; exit 2 ;;
esac

CC=${CC:-cc}
tmp=$(mktemp -d "${TMPDIR:-/tmp}/long_uid.XXXXXX")
trap 'rm -rf "$tmp"' EXIT

flags=(-std=c11 -Wall -Wextra -Werror -Wpedantic -Wshadow -Wstrict-prototypes -Imain)
if $sanitize; then
    flags+=(-O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all)
else
    flags+=(-O2)
fi

"$CC" "${flags[@]}" tests/long_uid.c main/link.c -o "$tmp/long_uid"
"$tmp/long_uid"

#!/bin/bash
set -eo pipefail
cd "$(dirname "$0")/.."
export IDF_TOOLS_PATH="$PWD/.local/idf"
export PATH="$PWD/.venv/bin:$PATH"
source upstream/esp-idf/export.sh >/dev/null
case "${1:-}" in
    "") variant=rx4 ;;
    --trace) variant=rx4-trace ;;
    --seek) variant=rx4-seek ;;
    --endurance|--soak) variant=rx4-${1#--}
        [[ ${2:-} =~ ^[0-9a-f]{8}$ && $2 != 00000000 ]] || { echo "Expected a nonzero public 8-digit lowercase hex UID" >&2; exit 2; } ;;
    *) echo "Use build_rx4.sh [--trace|--seek|--endurance UID|--soak UID]" >&2; exit 2 ;;
esac
mkdir -p ".local/$variant"
cp -R upstream/esp32-s3-elrs-receiver/firmware/. ".local/$variant/"
cd ".local/$variant"
# Fixed public test UID and rate. Never load a persisted auto-TX or servo configuration.
if [[ $variant == rx4-trace ]]; then
    python3 ../../scripts/rx_trace.py
elif [[ $variant == rx4-endurance || $variant == rx4-soak ]]; then
    python3 ../../scripts/rx_trace.py "$1" "$2"
elif [[ $variant == rx4-seek ]]; then
    python3 ../../scripts/rx_trace.py --seek
else
    python3 ../../scripts/rx_trace.py --guard-only
fi
idf.py -B "../../build-$variant" -DIDF_TARGET=esp32s3 build

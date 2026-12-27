#!/bin/bash
# Single supervised run. Requires the matching images already flashed.
set -euo pipefail
cd "$(dirname "$0")/.."
if [[ $# -lt 6 || $1 != --shielded-no-actuators || $2 == "$3" || $6 != *.log ]]; then
    echo "Usage: $0 --shielded-no-actuators TX_PORT RX_PORT UID CYCLES NEW.log [--test silence|probe|normal] [--recovery 0|1] [--capture adaptive|whole] [--nap 0|1] [--loss-iq]" >&2
    exit 1
fi
tx=$2 rx=$3 uid=$4 cycles=$5 log=$6
shift 6
if [[ -e "$log" || -e "${log%.log}.sha256" ]]; then
    echo "Choose a new log path. Log or firmware manifest already exists at ${log%.log}" >&2
    exit 1
fi
# Check the CLI before resetting either board.
.venv/bin/python scripts/soak.py --help >/dev/null
mkdir -p "$(dirname "$log")"
set -C
shasum -a 256 build-soak/s3link.{bin,elf} build-rx4-soak/esp_sdr.{bin,elf} > "${log%.log}.sha256"
.venv/bin/esptool --chip esp32s3 -p "$rx" run
.venv/bin/esptool --chip esp32s3 -p "$tx" run
# As in the original trials, allow 2 s to boot then 1 s for serial
# startup in soak.py. The board independently reports time since reset.
sleep 2
exec .venv/bin/python scripts/soak.py --tx "$tx" --rx "$rx" --uid "$uid" \
    --cycles "$cycles" --log "$log" --shielded-no-actuators "$@"

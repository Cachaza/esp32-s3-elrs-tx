#!/bin/bash
set -eo pipefail
cd "$(dirname "$0")/.."
export IDF_TOOLS_PATH="$PWD/.local/idf"
export PATH="$PWD/.venv/bin:$PATH"
source upstream/esp-idf/export.sh >/dev/null
mkdir -p .local/rx4
cp -R upstream/esp32-s3-elrs-receiver/firmware/. .local/rx4/
cd .local/rx4
# Fixed public test UID and rate. Never load a persisted auto-TX or servo configuration.
sed -i.bak -e 's/out_load(); ser_start(); bind_run=bind_wanted();/(void)out_load; (void)ser_start; (void)bind_wanted; bind_run=false;/' \
  -e 's/else if (!elrs_uid_load(u)) return;/else memcpy(u, (uint8_t[]){0,0,0x12,0x34,0x56,0x79}, 6);/' \
  -e 's/model_load(); if (bind_run) rate_force=21;/(void)model_load; rate_force=27;/' main/targets/esp32/command.h
python3 ../../scripts/rx_trace.py
idf.py -B ../../build-rx4 -DIDF_TARGET=esp32s3 build

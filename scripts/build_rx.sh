#!/bin/bash
set -eo pipefail
cd "$(dirname "$0")/.."
export IDF_TOOLS_PATH="$PWD/.local/idf"
export PATH="$PWD/.venv/bin:$PATH"
source upstream/esp-idf/export.sh >/dev/null
# The logger must never drive the XIAO servo or LED pins on our DevKit.
mkdir -p .local/logger
cp -R upstream/ChiplessLRS/esp-sdr-main/. .local/logger/
cd .local/logger
target=main/targets/esp32s3
cat > "$target/elrs_servo.h" <<'STUB'
static bool servo_begin(void) { return true; }
static void servo_packet(const uint16_t *unused) {}
static void servo_end(void) {}
STUB
sed -i.bak 's/f->led_ours = burst_gpio_unused(FOLLOW_LED_GPIO);/f->led_ours = false;/' "$target/elrs_follow.h"
idf.py -B ../../build-rx -DIDF_TARGET=esp32s3 '-DSDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.defaults.iqb' build

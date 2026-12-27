#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
rx=upstream/ChiplessLRS/esp-sdr-main/main/targets/esp32s3
mkdir -p .local
cc -std=gnu11 -O2 -Wall -Wextra -Werror -Imain -I"$rx" \
  tests/sim.c main/link.c main/wave.c "$rx/lora_rx.c" "$rx/elrs_link.c" -lm -o .local/sim
.local/sim
cc -std=gnu11 -O2 -Wall -Wextra -Werror -Imain tests/check_wave.c main/wave.c -lm -o .local/check_wave
.local/check_wave >.local/wave.txt
c5=upstream/elrs-sdr-tx-esp32c5/firmware/main/core
s3=upstream/esp32-s3-elrs-receiver/firmware/main/elrs
cc -std=gnu11 -O2 -Imain -I"$c5" -I"$s3" tests/v4.c main/link.c main/wave.c \
  "$c5/elrs4_ota.c" "$c5/flrc_codec.c" -lm -o .local/v4
.local/v4
cc -std=gnu11 -O2 -Wall -Wextra -Imain -I"$c5" tests/protocol.c main/link.c main/wave.c \
  "$c5/elrs4_ota.c" "$c5/flrc_codec.c" -lm -o .local/protocol
.local/protocol
cc -std=gnu11 -O2 -Wall -Wextra -Werror -Imain tests/filter.c -o .local/filter
.local/filter
python3 tests/test_rx_acquire.py
scripts/long_uid.sh
python3 tests/test_recovery.py
cc -std=c11 -O2 -Wall -Wextra -Werror -Imain tests/module.c main/link.c -o .local/module
.local/module

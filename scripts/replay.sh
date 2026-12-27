#!/bin/bash
# Check the archived measurements offline. Never opens a device.
set -euo pipefail
cd "$(dirname "$0")/.."
logs=docs/evidence
mkdir -p .local
cc -std=gnu11 -O2 -Wall -Wextra -Werror -Imain tests/capture.c main/link.c -o .local/capture
for name in bench2 bench3; do
    python3 scripts/check_log.py v3 "$logs/$name.log"
    .local/capture < "$logs/$name.log"
done
python3 scripts/check_log.py v4 "$logs/v4-1.log"
for name in tlm3 fixture1; do
    python3 scripts/check_log.py stats "$logs/$name.log"
done
for name in fixture2 fixture3 fixture4; do
    python3 scripts/check_log.py fixture "$logs/$name.log"
done
# Regression: a clean TX scheduler alone cannot establish telemetry reception.
for failed in bench1 tlm1 tlm2; do
    if python3 scripts/check_log.py stats "$logs/$failed.log" >/dev/null 2>&1; then
        echo "Unexpected acceptance of $failed" >&2
        exit 1
    fi
done
python3 tests/check_validation.py
python3 tests/check_cleanup.py
for series in gains repeat; do
    python3 scripts/analyze.py --quarantine --manifest "$logs/validation/binaries.sha256" \
        "$logs/validation/$series/"*.log
done
python3 scripts/analyze.py --manifest "$logs/validation/instrumented.sha256" \
    "$logs/validation/final.log" "$logs/validation/confirm/"*.log
python3 scripts/analyze.py --manifest "$logs/validation/guard.sha256" "$logs/validation/guard/"*.log
python3 scripts/startup_report.py --manifest "$logs/startup/firmware.sha256" "$logs/startup/pairs"
for series in control runs simd; do
    python3 scripts/maintenance_report.py --manifest "$logs/maintenance/$series.sha256" "$logs/maintenance/$series"
done
python3 scripts/maintenance_report.py --cold --manifest "$logs/maintenance/cold.sha256" "$logs/maintenance/cold"
python3 scripts/maintenance_report.py --manifest "$logs/maintenance/simd.sha256" "$logs/maintenance/tx-reset"
cc -std=gnu11 -O2 -Wall -Wextra -Werror -Imain tests/probe_order.c main/link.c -o .local/probe_order
.local/probe_order
python3 tests/check_acquisition.py
for series in band phase combined revised reset priority seek seek-reset; do
    python3 scripts/acquisition_report.py --manifest "$logs/acquisition/$series.sha256" \
        --experiment "$series" "$logs/acquisition/$series"
done
cc -std=c11 -O2 -Wall -Wextra -Werror -Iscripts tests/fixture_guard.c -o .local/fixture_guard
.local/fixture_guard
python3 tests/check_endurance.py
python3 scripts/endurance_report.py "$logs/endurance"
python3 tests/check_soak.py
python3 scripts/soak_report.py "$logs/soak/"*.log
python3 scripts/soak_pll.py "$logs/soak/long.log" "$logs/soak/reserve.log"
python3 scripts/soak_pairs.py "$logs/soak"
python3 tests/check_rc_loss.py
python3 scripts/rc_report.py "$logs/rc"

python3 tests/check_module.py

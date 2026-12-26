# Receiver calibration and first telemetry replies

[Reset trials](evidence/maintenance/cold/) · [Calibration trials](evidence/maintenance/runs/) · [Replay](../scripts/maintenance_report.py) · [Previous timing spike](startup.md#where-a-latency-spike-came-from)

## First burst after a reset

On this pair of ESP32-S3s, the receiver repeatedly missed four telemetry transmissions on its first hop sequence. Caching the tuning values before the sequence eliminated those four errors in each of four trials. The one-time preparation took 32.94 to 35.53 ms.

| Four fresh receiver starts each | Normal | Preloaded |
|---|---:|---:|
| Telemetry windows | 240 | 240 |
| RX attempts | 160 | 160 |
| RX errors after a full retune | 16 | 0 |
| Replies decoded at TX | 140 | 159 |
| Tracked uplinks including acquisition, out of 3,600 | 3,322 | 3,208 |
| RC updates after matching sync, out of 2,392 | 2,380 | 2,384 |
| First tracked packet, range in ms | 256 to 300 | 176 to 684 |
| First channel update, median in ms | 1,288 | 1,288 |

The TX decoded 140 of 144 attempts that returned success in the normal group and 159 of 160 in the preloaded group. The result shows a startup scheduling improvement. It says little about sensitivity or steady-state reception. Tracking started later in some preloaded trials. Four trials per group on the same board pair and hop sequence cannot settle whether preparation affected acquisition. The channel times start at the first scheduled uplink and exclude preparation.

Each pair used the same two images, normal sync schedule, receive gain index 32, public UID and 1:16 telemetry. The computer reset the RX before each run. Order was normal, preloaded, preloaded, normal twice. Two blocks repeat both pair orders. The TX stayed powered. All eight passed the channel and timeout checks. The [three diagnostic runs](evidence/maintenance/control/) that motivated this experiment are separate. The first showed four full retune failures, the second decoded 40/40 without preloading and the third missed the first freshness check.

## Five-minute calibration

The [earlier run](evidence/startup/pairs/027.log) lost five consecutive uplinks during an 18.10 ms recalibration. This time I ran 29 separate 3.84 s bursts. At about 11 s between starts, that covers a five-minute deadline and a follow-up check. The boards stayed on between runs.

In [run 027](evidence/maintenance/runs/027.log), the calibration clock was at 295.405 s. Preparation, including the calibration and restore, took **20.34 ms before transmission**. The next run confirmed the clock restarted. No calibration occurred in any of the 29 trace windows. The longest gap after tracking was two uplinks and the highest estimated parser-to-decode delay after matching was 14.74 ms. This tests one timer event. It does not solve recalibration on a continuous link.

**Acquisition still failed.** Eighteen runs matched at 1.28 s and passed all checks. Ten matched at 2.56 s, including the run that serviced calibration. All ten missed the first freshness check. [Run 019](evidence/maintenance/runs/019.log) first tracked at 2.988 s, after the last scheduled sync. It recorded 199 packets, applied no channels, reported loss throughout and attempted no replies.

Across the series the RX tracked 18,082 of 26,100 uplinks. After a matching sync it applied 13,679 of 13,754 scheduled RC updates. The TX decoded 899 of 918 attempted replies across 1,740 windows. No receiver transmit errors were recorded. The post-sync counts exclude the acquisition interval and the entire unmatched run. See the [latency method](validation.md) for what the timing estimate includes.

## How it works

The trace receiver supports two optional commands. Both require replies off, an inactive output state and the fixture rate. The capture task drains both buffers, waits for the worker and resets tracking as it would for a repeated `TXRATE 27`. It checks that ADC and DAC are idle and verifies the radio configuration before maintenance. The host checks both output guards and the receiver die temperature before enabling replies.

- `TRACE PREP` services the five-minute recalibration when its deadline falls within the next six seconds or the DC tables are stale. The horizon covers the host's bounded result wait. The host aborts if the preflight uses one second or more, reserving five seconds for setup and the 3.84 s burst. The first reply still starts the periodic clock if it hasn't been set. The original in-traffic fallback remains active.
- `TRACE PRIME` also visits the 60 scheduled reply slots in receive mode. It asks the existing tuning routine to populate only missing PLL entries. This UID produced 47 distinct frequencies. Normal PLL validation and refresh still apply. The fixture restores receive mode, invalidates the last hop and checks gain and calibration state before acknowledging.
- `TRACE REPLIES` records two characters per attempted reply. F marks a full retune during turnaround. Q means no full retune was observed, which can include a failure before any tuning. The second character is the magnitude of the return code in hex. Code 4 means setup finished within 60 µs of launch or serial input was pending. All 16 errors in the reset experiment were F4. The code alone cannot distinguish the two conditions.

The current firmware counts every call through the receiver's calibration wrapper between trace start and stop. A nonzero count fails the maintenance fixture check even if the calibration happened outside the on-air portion of that window. The separate `TRACE INFO` timestamps cover only the periodic in-traffic fallback. The earlier control and reset images counted through the summary query and all returned zero. These counters do not observe undocumented work inside the PHY.

## Transmitter filter

The S3 now mixes and decimates four outputs per SIMD iteration. The filter keeps the original fixed-point IQ, polarity, peak and partial-group behavior. [Host tests](../tests/filter.c) model the instructions and exercise split buffers, short tails and output limits. The profile command `MIXCHECK` runs the compiled S3 instructions without transmitting. It matched the scalar calculation on [65,792 synthetic outputs](evidence/maintenance/mixcheck.log), using both IQ polarities and every split of a 256-word buffer at four word alignments.

I set a 96,000-cycle target for a 3,200-output capture. At 240 MHz that is 400 µs, one tenth of the slot and about half the previous filter time. Each log records the maximum over 60 windows. In the 29 earlier bursts the highest maximum was 196,907 cycles (820.45 µs). All [eight SIMD bursts](evidence/maintenance/simd/) reported 33,129 cycles (138.04 µs). This measures only the mixer and peak calculation. The builds also differ in code placement and scheduling.

The transmitter waits until the equivalent end of a nine-bank uplink before sampling the next control input and preparing the radio. This avoids starting the TX front end earlier just because the filter finishes sooner. The shortest interval between returning from capture and that point was 815.57 µs. That interval can overlap decoding on the other core. It does not represent a reduction in stick latency or CPU utilization.

All eight passed the fixture checks. The TX scheduled 7,200 uplinks without a deadline miss, decoded 315 of 320 attempts across 480 windows and received 16 complete demo battery messages. The RX tracked 6,354 uplinks and applied 4,756 of 4,784 post-sync RC updates. Median estimated parser-to-decode time after sync was 7.57 ms. The 95th percentile of the absolute frame delimiter spacing residual was 2 µs. Minimum TX heap was 84,544 bytes, down 1,808 bytes. Core 1 was still at least 99.78% non-idle, including busy waits. These were successive runs on a warm receiver, so they cannot isolate a change in RF reception.

### First burst after a transmitter reset

The lowest launch lead in the eight runs was 68.15 µs on the first run. I then [reset only the TX four times](evidence/maintenance/tx-reset/), without running `MIXCHECK` first. Minimum launch lead was 66.23 to 68.31 µs in each first burst. The maximum filter time was 33,333 cycles (138.89 µs), and the smallest spare before the post-reply wait was 818.00 µs. All four passed with zero TX deadline misses. The minimum launch lead is taken over all uplinks. It cannot identify which slot set the minimum or measure radiated carrier duration.

There were 147 decoded replies out of 152 attempts in 240 windows. One [Q7](evidence/maintenance/tx-reset/000.log) means the receiver interrupted playback because serial input was pending. USB status probes can interfere with replies. This was a different failure from F4. A passive measurement of telemetry reliability is still needed.

## Reproduce

Use the [instrumented bench setup](bench.md#instrumented-validation). Leave the handset and all outputs disconnected. Use an isolated RF path. The current trace build and runner must match. The control, cold and maintained series used the original TX profile image from `e42bf20`. The control RX came from `8a90904`, the cold-start RX from `6b90078` with the runner at `18e457e`, and the maintained RX from `b1b70a2`. The SIMD and TX reset trials used the TX profile at `9013146` and the same maintained RX. The adjacent SHA-256 manifests record the exact binaries and both ELF identities. Rebuilds can differ by build metadata.

```sh
scripts/replay.sh
# Hardware only, with TX and RX set to the two serial ports
.venv/bin/python scripts/series.py --tx "$TX" --rx "$RX" --shielded-no-actuators \
  --stop-c 60 --out .local/new-cold --compare-prime --gains 32 32 32 32 32 32 32 32
# Reset RX once before starting the maintained series
.venv/bin/python scripts/series.py --tx "$TX" --rx "$RX" --shielded-no-actuators \
  --stop-c 60 --out .local/new-runs --maintenance --prime --gains $(python3 -c 'print("32 "*29)')
```

For the SIMD series, flash the new profile TX and keep the maintained RX powered. Send `MIXCHECK` over the idle TX console at 115200 baud. Require `MIXOK cases=2056 outputs=65792 pie=1` for the tested build. Run the same maintenance command with eight gains of 32 and a fresh output directory. This matches the number of bursts in the reset comparison and covers 480 filter calls. For the four first-burst checks use the following loop. Stop on any failed check.

```sh
set -e
mkdir .local/new-tx-reset
for i in 000 001 002 003; do
  .venv/bin/python -m esptool --chip esp32s3 -p "$TX" run
  sleep 3.84
  .venv/bin/python scripts/series.py --tx "$TX" --rx "$RX" --shielded-no-actuators \
    --stop-c 60 --out ".local/new-tx-reset/$i" --maintenance --prime --gains 32
done
```

The 60 °C stop is the existing bench precaution, not a component rating. The runner requires the RX to confirm shutdown after each burst and leaves at least one hop sequence of silence between commands. Replaying a failed freshness check preserves that result. A broken image identity, inconsistent packet record or missing reply summary is an analysis error.

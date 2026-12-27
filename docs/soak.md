# Continuous 250 Hz bench tests

Two ESP32-S3 N16R8 boards ran the 4.x Wide fixture on an isolated bench. The TX generated CRSF over UART loopback. The RX ran the pinned villimikko firmware with physical outputs disabled. All measurements here use test UID `12345679` unless specified. The handset and a stock receiver were absent.

The [RC loss experiments](rc-loss.md) repeat this test with longer receiver recordings and earlier capture after replies.

## Two 245.76 s runs

Each test had 61,440 consecutive slots. Of these, 57,408 were RC updates, 192 were sync packets and 3,840 were reserved for telemetry. The denominators include acquisition, missed launches and failed decodes. The transmitter completed each run with 57,600 uplinks and 518,400 waveform buffer fills with zero reported deadline misses.

| Measurement | [Initial run](evidence/soak/long.log) | [Earlier PLL refresh](evidence/soak/reserve.log) |
| --- | ---: | ---: |
| RC updates applied | 57,249 (99.7230%) | 57,281 (99.7788%) |
| Telemetry replies decoded | 3,823 (99.5573%) | 3,831 (99.7656%) |
| Reply attempts / launch errors | 3,840 / 13 | 3,839 / 0 |
| Demo battery frames reconstructed | 192 | 192 |
| Missed RC slots immediately after replies | 49 | 21 |
| Longest interval between received RC slots, nominal | 12 ms | 16 ms |
| Largest SFD interval deviation from slot spacing | 47 µs | 39 µs |
| First acquisition sync SFD to first applied RC | 16.817 ms | 19.696 ms |
| Software link timeout after last update | 503 ms | 503 ms |
| Minimum TX launch lead at 240 MHz | 72.75 µs | 59.97 µs |
| TX minimum free heap | 78,100 B | 74,520 B |
| Peak reported TX / RX temperature | 54 / 52 °C | 54 / 52 °C |

**Both missed the 99.9% target.** At this length the allowance is 57 missed RC slots and 3 missed telemetry windows. The second run lost 127 and 9 respectively. Of those nine, one had no attempt and eight had an attempt without a valid decode. Testing an extra alignment 195 µs earlier than the nominal offset on misses recovered none. The extra search runs in diagnostic mode only.

The TX profile includes setup, waits and reporting. Core 0 was about 6.3% busy and core 1 about 99.97% busy in both runs. The latter includes spinning to hit radio deadlines. These are scheduler counters. They don't measure RF accuracy, handset latency, RX CPU usage or spare compute. Receiver timestamps measure spacing between packets that survived decoding. A 250 Hz schedule with a 1:16 telemetry ratio cannot deliver 250 RC updates per second.

### Why telemetry failed late in the first run

The S3 receiver caches a PLL setting for each oscillator frequency. Its eight-bit use counter forces a full tune on the 256th visit. Receiving on channel c uses 2396.4 + c MHz. Replying uses 2400.4 + c MHz, so the two directions share counters. The [model](../scripts/soak_pll.py) reconstructs the hop order from the UID. Claude independently predicted the same 13 windows.

All 13 predictions matched the original RX's F4 codes, beginning at 163.84 s. F means a full tune during reply setup. Status 4 means setup passed the launch deadline minus 60 µs or serial input was pending. The exact match supports a retune timing problem. The code doesn't distinguish the two causes directly.

In the soak build the RX now refreshes a cached frequency on a receive visit when its counter is already at 253 or 254. Each 80-hop block visits every RX frequency once. At most two telemetry visits can intervene before the next receive visit. Refreshing one use later still predicts a missed launch on this UID. The original lock check and fallback remain in place. The model assumes no skipped visits or PLL refusals. The four highest TX frequencies never get an RX visit, but even the worst case gives 192 visits in this bounded test.

The second run recorded all 46 predicted early refreshes. All 3,839 attempts used the quick path. No first RC opportunity following a predicted RX refresh was missing, versus 1 of 33 before. One reply was never attempted, so its attempt index cannot be mapped to an exact slot. The two builds also differed in watchdog policy, serial timing and diagnostic instrumentation. These two observations don't establish a general improvement in RC performance.

### What the captures prove

The original [incorrect arm and throttle update](endurance.md#a-bad-channel-update-passed-crc) still passes the upstream CRC and unpacker. Its original IQ was never recorded. The fixed fixture now rejects contradictory channel vectors before updating channel state or telemetry history. It records the first contradiction, neighboring packets, path and candidate index. Later builds also retain timing and frequency estimates and copy the samples outside the receiver lock. A rejected packet may already have influenced the tracking loop. This fixture guard depends on knowing the test vector and cannot protect arbitrary handset traffic.

[Probe one](evidence/soak/probe.log) and [probe two](evidence/soak/grid-probe.log) deliberately copied 3,115 complex samples at slot 2,908. These are filtered, blanked decoder inputs at 1.625 MS/s. An independent NumPy matched filter reconstructed `54000004c0bf6bcd` with zero Hamming corrections from each, using neither the expected word nor CRC to select the alignment. Both match the receiver and TX evidence. Re-encoding the earlier bad word gives differences near a one-bin shift for 9 of the first 10 symbols and only 11 of all 22. Timing remains a hypothesis. Neither clean probe reproduces the failure.

Each page covers 256 slots. The TX logs actual ACK bits and a 32-bit FNV-1a checksum over generated payloads. The RX logs a receipt bitmap and a separate checksum over recorded nonces, hop indices and payloads. Offline replay regenerates expected bytes. The two long runs passed all 240 pages each, with zero guard events. Checksums can collide and can't establish what a third-party receiver would see over the air.

The [first heartbeat control](evidence/soak/lease.log) and [repeat](evidence/soak/partial.log) stopped after 1,920 slots without host renewal. The repeat retained all 1,800 generated inputs including the last partial page. The [one-minute check](evidence/soak/minute.log) delivered 14,308 of 14,352 RC slots and 958 of 960 replies. The first long run's final status showed one lock reset after approximately 1.8 s of serial output. The receiver drops lock after 250 consecutive misses. All scheduled windows were attempted, and the final data and single sync lock are consistent with an end-of-run reset. Later runs sample status before the dump.

The [final probe](evidence/soak/final-probe.log) also matched on all 22 symbols. The [even UID probe](evidence/soak/mirror-probe.log) for `12345678` captured only 1,653 samples. Its 11 complete data symbols include 64 systematic bits and two parity bits. Searching all whole-sample offsets gave one distinct parity-consistent, CRC-valid word at offset 64, `90000004c0bf6b20`. It matches the generated and recorded bytes. This short replay uses CRC to select a candidate, so it provides weaker evidence than the three full captures.

## First RC update after a reply

Neon identified a timing problem worth testing. The receiver normally starts 45 µs earlier for a whole capture, but it uses the shorter capture's timing after telemetry. The optional experiment requests both the earlier aim and a whole capture. If the earlier deadline has already passed it restores the original plan. If the worker is busy it falls back to the shorter recording. Claude flagged the deadline difference during review. A host test now checks the boundary.

I reset both boards before every 15.36 s run. I used the same firmware images within each UID. The order was off, on, on, off for [12345679](evidence/soak/pair0.log) and on, off, off, on for [12345678](evidence/soak/even0.log). Each setting per UID covers 7,176 RC slots, of which 456 immediately follow a telemetry window. Every twentieth reply precedes a sync instead of RC.

| UID | Capture setting | Misses after replies | All RC misses | Telemetry decoded |
| --- | --- | ---: | ---: | ---: |
| 12345679 | Original | 6 | 21 | 478 / 480 |
| 12345679 | Earlier whole | 3 | 19 | 479 / 480 |
| 12345678 | Original | 2 | 25 | 478 / 480 |
| 12345678 | Earlier whole | 1 | 17 | 478 / 480 |

Combined, the first-slot loss count fell from 8 to 4 out of 912 and total RC misses fell from 46 to 36 out of 14,352. The enabled runs used 947 whole recordings and 9 fallbacks. No planned post-reply slots were skipped or demoted. There are only four runs per setting, and the change affects both timing and capture length. It's still opt-in. Repeat with `--recovery 0` and `--recovery 1` on a fresh board reset per run. Use [the comparison script](../scripts/soak_pairs.py) to check run order, manifests and counts.

An [earlier control](evidence/soak/after-a1.log) counted 243 captures because its diagnostic counter kept running after the final window. It failed the original interval check and is excluded from the comparison. The replacement counts only the 239 post-reply slots inside each burst and separately reports planned, skipped and completed captures.

## Reproduce

From the repository root, run `scripts/replay.sh` for offline integrity checks. Run `scripts/test.sh` and `scripts/upstream_test.sh --self-check` with the [pinned sources](../sources.lock). The IQ analysis also needs NumPy (tested with 2.5.5).

```sh
python3 scripts/soak_report.py docs/evidence/soak/*.log
python3 scripts/soak_pairs.py docs/evidence/soak
.venv/bin/python tests/check_soak_iq.py
python3 scripts/soak_report.py --tx-only docs/evidence/soak/partial.log
python3 scripts/soak_pll.py docs/evidence/soak/{long,reserve}.log
.venv/bin/python scripts/soak_iq.py --scan docs/evidence/soak/probe.log
.venv/bin/python scripts/soak_iq.py docs/evidence/soak/grid-probe.log
```

For another controlled run, use the [bench prerequisites](bench.md). Both S3 boards must be in a shielded or attenuated conducted setup, with no vehicle or actuators. The RX needs the N16R8 PSRAM configuration. Set `TX` and `RX` to the corresponding serial ports. The builds are separate from the default and 15.36 s fixtures.

```sh
scripts/build.sh soak
scripts/build_rx4.sh --soak 12345679
(cd build-soak && ../.venv/bin/esptool --chip esp32s3 -p "$TX" -b 230400 write-flash @flash_args)
(cd build-rx4-soak && ../.venv/bin/esptool --chip esp32s3 -p "$RX" -b 460800 write-flash @flash_args)
scripts/run_soak.sh --shielded-no-actuators "$TX" "$RX" 12345679 1 .local/control.log --test silence
scripts/run_soak.sh --shielded-no-actuators "$TX" "$RX" 12345679 1 .local/sample.log --test probe
scripts/run_soak.sh --shielded-no-actuators "$TX" "$RX" 12345679 16 .local/long.log --recovery 0
```

Use a new log path per run. The runner records image hashes, resets both boards, verifies their ELF identities and starts a fresh acquisition. A normal run below either target exits 2 after storing the log and printing metrics. The offline report checks integrity by default. Add `--require-target` to enforce both rates there too. A silence control earns no delivery credit. For interrupted runs, use `--tx-only` to verify generation through the last observed packet. This does not certify transmission. Analyze a captured incident with `soak_iq.py --scan`. It reports mismatches as failures.

A joint hop/nonce period lasts 3,840 slots. The 16-period maximum fits a 16-bit slot number and leaves time before the RX's 300 s calibration backstop. At each 960-slot boundary the TX yields one tick for the five-second idle watchdog. Later images enable reset on a watchdog timeout. A host heartbeat follows a successful RX check once per 3.84 s. Missing renewals expire after two such intervals. Any other input requests cancellation on the next 16-slot boundary. The 60 °C stop uses onboard readings, with the host checking RX and firmware checking TX. The lease controls the TX only. If the host disappears, reset both boards and verify RF is off. The test did not simulate unplugging power or damaged hardware.

The initial TX and RX sources are at `5a199bd`. The PLL experiment is at `9c38a6d`. Use the log's adjacent SHA-256 manifest to identify actual images. Rebuilding can change ELF hashes. The standard fixture is still limited to 3.84 s. These results don't establish unlimited operation, receiver sensitivity, emissions compliance, range, failsafe behavior on a vehicle or interoperability with stock hardware.

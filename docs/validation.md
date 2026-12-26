# Native S3 validation, 26 December 2026

[Reproduce the tests](bench.md#instrumented-validation) · [Raw records](evidence/validation/) · [Upstream comparison](upstream.md) · [HW-237 assessment](hw-237.md)

Two ESP32-S3 N16R8 boards ran in the same isolated, actuator-free setup. The transmitter used hardware UART loopback at 400 kbaud and synthetic 200 Hz CRSF. The receiver used villimikko's firmware with the rate forced to 250 Hz, UID suffix 12345679 and no flight controller. There was no stock receiver, physical handset connection, calibrated path loss or external clock. The geometry was not recorded. These measurements apply to the particular pair and setup.

## 60 repeated starts

[Raw trials](evidence/validation/repeat/) at receive index 32 span 640.06 seconds on the RX clock, with 230.4 seconds of scheduled operation. Each 3.84 s burst has 900 uplinks and 60 telemetry windows. Each trial resets the receiver's rate search, with the same boards kept powered. This tests repeated acquisition and resource stability across idle periods. It leaves continuous streaming and sustained heating untested. Sixty runs would give a 95.4% chance of seeing at least one independent 5% event. This explains the sample size only. The trials share hardware, firmware and temperature history.

| Observable | Result |
|---|---:|
| TX completed schedules with no refill miss | 60/60 |
| First mapped packet, median / p95 / max from scheduled start | 290 / 1,280 / 2,484 ms |
| First recorded sync | 57 at 1.28 s, 3 at 2.56 s |
| Schedule-matched packets including search | 47,786/54,000 (88.49%) |
| From first mapped packet in each run, including sync | 47,786/47,819 (99.93%) |
| RC packets after first recorded sync, excluding later sync and reply slots | 34,955/34,983 (99.92%) |
| Longest consecutive missing uplink run after first mapped packet | 6 opportunities |
| Telemetry decoded / attempted / scheduled | 2,331 / 2,340 / 3,600 |
| Receiver reply errors / stats decoded / battery messages / ACK increments | 9 / 1,980 / 117 / 351 |

The receiver can track the hopping pattern before it matches a sync. Its channel updates and telemetry depend on that match. The first 20 reply windows normally passed unused. The second sync was missed in runs [013](evidence/validation/repeat/013.log), [037](evidence/validation/repeat/037.log) and [039](evidence/validation/repeat/039.log). All three failed the channel sample check. The other 57 had the expected values but their first snapshots preceded the first recorded sync. A retained value can pass that check. The later builds below count fresh updates. None of these fractions measure propagation loss alone.

Run 037 initially reported five CRC-valid packets with impossible nonce/hop pairs. The following trace timestamps imply slots 346, 347, 353, 354 and 355. Their payloads fit those slots, but their reported indices were 16 and 18 instead of 86 and 88. The tracker then converged. The strict analyzer rejects this trace. The archived replay uses `--quarantine` to print and exclude those five records, leaving 47,786 of 47,791 receiver-counted packets. No raw records were edited.

## Timing and resource use

| 60-run measurement | Median | p95 | Maximum |
|---|---:|---:|---:|
| Input age at scheduled launch, all mapped RC | 3.322 ms | 5.328 ms | 5.337 ms |
| Estimated parser to RX decode, after first sync | 7.546 ms | 10.731 ms | 32.841 ms |
| Same, outside first 40 trace records and pre-reply slots | 6.785 ms | 9.555 ms | 11.895 ms |
| Same, immediately before scheduled replies after sync | 11.738 ms | 13.753 ms | 32.841 ms |
| Absolute RX SFD spacing error, all mapped packet pairs | 0 µs | 1 µs | 18 µs |
| TX core 0 non-idle time per run | 17.62% | 18.71% | 28.52% |
| TX core 1 non-idle time per run | 99.78% | 99.79% | 99.79% |

The [analyzer](../scripts/analyze.py) maps the low eight nonce bits and hop index to one scheduled slot. It verifies packet type, fixture fields and CRC. The receiver records only accepted packets while tracking. Lost packets have no timing samples. The CRC check tests trace consistency, not independent demodulation. Quantiles pool eligible packets or pairs across runs, using an interpolated median and nearest-rank p95. The overall `latency` diagnostic includes pre-sync traffic. Use `post_latency` for the post-sync row.

The estimate adds the TX parser age at scheduled launch, 16 chirps to the start of the frame delimiter (1,260.31 µs), and the receiver's local elapsed time from estimated SFD to just before recording the decoded packet. It excludes stick sampling, the 650 µs input frame, parser wakeup, receiver outputs and flight controller processing. Launch error, filtering and the SFD estimator can bias it. Spacing error subtracts 4,000 µs per elapsed slot, including missed slots. Its residual includes clock drift and decoder error. No common-clock end-to-end measurement was made.

The receiver defers some decoding until after sending a reply. The long tail and longest gaps in runs [027](evidence/validation/repeat/027.log) and [055](evidence/validation/repeat/055.log) are about 300 s apart, consistent with the receiver's periodic recalibration in `turnaround.h`. That call was not timestamped, so causation is unconfirmed.

The profile covers setup through reply reporting. Non-idle time includes polling and interrupts. Free heap was 92,492 bytes at each endpoint, lifetime minimum 86,352 bytes and console stack low-water mark 5,908 bytes. Maximum bank fill was 172.87 µs against a 338.825 µs budget. Minimum measured launch lead was 169.43 µs. The maximum telemetry filter time reached 821.27 µs. The earlier unprofiled path took about 591 µs and used a cheaper bitwise peak proxy. The effect of each change is unisolated. End readings were 48–49 °C TX and 52–53 °C RX. These are [die sensors](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-reference/peripherals/temp_sensor.html). RX processor utilization, ambient temperature and current were not measured.

## Receive gain

The [original demo](results.md) decoded 78/80 replies with receiver-reported uplink RSSI around −72 to −73. The [first repeat](evidence/validation/baseline.log) decoded 14/40 at a reported −56. [Tracing](evidence/validation/traced.log) also yielded 14/40. The [profile pilot](evidence/validation/pilot.log) gave 20/40. The bench changed between campaigns in ways we cannot quantify. RSSI is an uncalibrated uplink indication and does not measure downlink level.

| TX telemetry receive index | [Sweep](evidence/validation/gains/), four runs each | Matched uplinks / 3,600 | Peak absolute mixer sum |
|---|---:|---:|---:|
| 16 | 160/160 | 3,308 | 346–619 |
| 32 | 160/160 | 3,332 | 1,919–1,986 |
| 48 | 160/160 | 3,382 | 1,986 |
| 63 (default) | 79/160 | 3,296 | 1,979 |

Each group had 240 scheduled windows. TX gain stayed at its minimum. Index 32 was the middle of the three better settings and was selected for the separate 60 trials. After reflashing, index 16 reached 1,983–1,985 in the next five tests. This is a maximum over the entire run, including empty windows. These numbers establish neither ADC clipping nor calibrated sensitivity. Keep gain configurable.

## Fresh controls and link loss

The [first instrumented run](evidence/validation/final.log) and [eight repeats](evidence/validation/confirm/) on `a09b222` moved the CH1 transitions later and sampled update counts. Eight of nine runs passed all three freshness checks. [007](evidence/validation/confirm/007.log) had zero new updates at the first sample. All nine later flagged loss 502–505 ms after their last update. The measured 5,073 channel updates matched the post-sync traces exactly. The TX decoded 338 of 340 attempts across 540 windows. The RX ran its own 5 ms timer with no GPIO outputs configured. A manual command could have configured outputs in this revision, so use the guarded build below.

### Guarded firmware, 9e16ac2

[Eight more bursts](evidence/validation/guard/) used the same balanced sequence of indices 16 and 32. The receiver rejects TXOUT and TXSER configuration. The channel query remains read-only. The runner checks both refusal replies before enabling RF. This build also drains the available UART bytes without waiting an extra scheduler tick for a 27th byte.

- All 24 snapshots showed fresh, expected CH1–12 values with arm low. The receiver's update counter advanced by 4,773. Replay found exactly 4,773 matching RC records out of 4,784 post-sync opportunities. The receiver counted 6,168 of 7,200 total uplinks including acquisition.
- The receiver reported software link loss in 501–504 ms on all eight interruptions. Its timeout is 500 ms, checked every 5 ms at millisecond resolution. No electrical output was tested.
- The transmitter decoded 310/320 attempted replies in 480 windows. All ten missing replies coincide at run level with ten RX transmit errors in [the first run](evidence/validation/guard/000.log). The remaining seven runs decoded 40/40 each. The 16 battery messages were synthetic. The test stops at reassembly and does not show handset delivery. This small sample does not isolate a cold-start effect.
- [RF-disabled tests](evidence/validation/dry-guard.log) accepted both 26 and 27-byte RC records. With no valid input the TX scheduled zero packets. Stopping input after 256 records and corrupting all subsequent checksums both stopped scheduling at slot 324, respectively 17,587 and 17,527 µs after the last valid parse. The scheduler checks once per 4 ms slot against a 16 ms cutoff. With alternating CRC errors it completed 960 slots. UART2 saw the expected 12 bytes and GPIO17 released after both polarities. These are local tests with no cable or handset attached.

### Evidence and independent checks

Use `scripts/replay.sh` without hardware. The [original sweep and repeat manifest](evidence/validation/binaries.sha256) identifies local build artifacts created with version `e82276f-dirty` during development of `ce7ad64`. Only the nine-character TX ELF prefix is present in those serial logs. The RX image cannot be authenticated retrospectively. The first baseline and early trace lack both identities. Preserve them as observations only. The [instrumented](evidence/validation/instrumented.sha256) and [guarded](evidence/validation/guard.sha256) manifests use clean source revisions `a09b222` and `9e16ac2` respectively. Replay checks both full ELF identifiers in each later trace. Binary hashes can change with build metadata. The test checks behavior across builds.

The [source comparison](upstream.md) ran upstream packet encoding, decoding, hopping and telemetry logic with simulated hardware. It caught all 21 deliberate code mutations. Independent Claude Opus reviews checked the protocol comparison, replay, fragment handling and fixture safety. Gemini reviewed timing and acquisition. These are software reviews of the same experiment. Independent RF validation still requires another implementation and measurement equipment.

## Remaining limits and comparison plan

| Class | What is established | Next measurement |
|---|---|---|
| Hardware and driver | A 520 KiB waveform exceeds the three 64 KiB playback banks. The S3 streams it using private PHY functions. The same radio alternates TX and RX. | Measure bank boundaries, switching, spurs and carrier leakage externally. The current short capture window and chosen filter are software decisions. |
| Software | Fixed 250 Hz Wide mode, forced channel clamps, one 3.84 s schedule, no 3.x return telemetry, no normal binding or dynamic power. The S3 RX can acquire late and delay decoding during replies. | Characterize real stock acquisition first. Use a separate monitored endurance fixture before extending the burst cap. |
| Untested | Stock interoperability, usable range, sensitivity, emissions, antenna effects, current, continuous thermal stability, vehicle response and physical CRSF latency. | No claim of parity with a dedicated module or flight readiness follows from these trials. |

1. Obtain a spare **2.4 GHz SX1280 ExpressLRS receiver** with an accessible CRSF TX pad and a **conventional 2.4 GHz ExpressLRS TX module**. Record hardware and firmware revisions. Configure matching UID, 250 Hz Wide, 1:16 telemetry, model match off. Test stock TX to stock RX first, then change only TX. Use stock TX to S3 RX to separate receiver artifacts. Measure both parked-rate and randomized cold starts. A full aircraft is unnecessary.
2. Capture the Grin FS-i6 SPORT waveform and ground with a high-impedance scope before wiring. Confirm voltage, polarity, pin assignment, frame rate and turnaround against [the handset guide](handset.md). The DC reading alone cannot identify UART settings. For latency, use the same timestamped CRSF stimulus for both transmitters, with the Pico or a logic analyzer watching actual TX input and receiver output on one clock. Match uniquely changing channel samples, count missing updates and report first-bit to last-bit delays and gaps. Capture real sensor input and handset replies the same way.
3. For RF comparison use known 50 Ω ports, a calibrated attenuator path, couplers, loads, power measurement and a spectrum analyzer or suitable VSA. Measure peak and average power, bandwidth, switching transients, harmonics and spurs across the hop set. Compare sensitivity versus attenuation at matched conducted power. Record supply current and temperature over time. PCB-antenna boards may require connector-equipped equivalents or a calibrated radiated fixture. A qualified lab must assess applicable compliance.
4. For the [HW-237](hw-237.md), start with unpowered photos of both sides and legible IC and module markings. The available header does not expose a documented amplifier input. No modification was made. Neither benefit nor electrical compatibility is established.

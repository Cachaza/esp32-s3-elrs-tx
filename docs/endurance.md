# Six binding UIDs at 250 Hz

[Captured traces](evidence/endurance/) · [Offline analysis](../scripts/endurance_report.py) · [Receiver acquisition](acquisition.md) · [Bench setup](bench.md)

**Bench only.** A receiver accepted an unexpected arm command during a 15.36 s test. [What happened at slot 2,908](#a-bad-channel-update-passed-crc) and [what changed](#what-changed-after-slot-2908).

## What I tested

Two ESP32-S3 N16R8 boards, the 4.x Wide schedule, normal sync packets and 1:16 telemetry. One S3 supplied synthetic channels via 200 Hz UART loopback. The other used the prepared stream search and preloaded tuning values. I reset the receiver before every run.

The TX nonce wraps every 256 slots. The hop sequence repeats every 960. Both line up again after 3,840 slots, or 15.36 s. That's four times the length of the [earlier tests](acquisition.md). Each run includes 3,588 RC slots, 12 syncs and 240 telemetry windows. A longer capture would need another way to distinguish identical nonce and hop pairs. The default commands still stop after one hop sequence.

I picked six public four-byte UID tails. The first pair differs by one bit and reverses the chirp polarity. The last two span the shortest and longest gaps between searchable hops among the 256 possibilities for the last byte of `123456xx`. Two other prefixes extend the range. Gap is the maximum distance between hop starts inside the receiver's search band, measured in 4 ms slots. Every sequence begins on the sync frequency, so catching the opener doesn't measure how well search handles a missed sync.

- **Warm TX** used `12345679`, `12345678`, `8172d36e`, `25a91c41`, `12345634`, `123456cb` in that order. The TX had already run a cancellation test.
- **Reset** used the reverse order, resetting both boards before every run.

I used the same compiled RX image per UID in both passes. The TX image changed between them to skip the final temperature read on a failed setup with zero completed frames. I kept the later probe-timing tests separate.

## Measurements

### A bad channel update passed CRC

The [first run with shifted USB queries](evidence/endurance/rejected/12345679-shift.log) **failed**. At slot 2,908 the receiver recorded `dc e8 0d 0d e2 bb e2 cf`. The CRC was correct for nonce 92 and the fixture UID. The four stick values were 488, 835, 544 and 751 instead of 0, 256, 0 and 767. The arm bit was high. Throttle and arm are forced low in the generator. The receiver's physical outputs were disabled.

The decoder passed the same buffer to the trace and the channel code. Its 3,580 updates account for every RC record, including this one. This is strong evidence that the S3 applied the wrong values internally. The next packet restored the sticks and arm about 4 ms later. The affected auxiliary channel, CH11, wasn't sent again until slot 2,917, about 36 ms later. None of the twelve USB snapshots caught it.

I added the eight bytes to the upstream [TX](../tests/upstream/tx.cpp) and [RX](../tests/upstream/rx.cpp) tests. ExpressLRS 4.x generates exactly those bytes for a different set of legal inputs and accepts their CRC and arm state. The original trace lacks TX payloads and captured IQ. A false decoder match is plausible. The evidence can't isolate the cause or tie it to the probe timing. The archive test fails if the ordinary verifier ever accepts that run.

### First two passes

All 12 runs acquired on the first sync. Each column pair shows warm TX followed by reset. These are two observations per UID on one pair of boards.

| UID tail | Search gap in slots | First update in ms | RC applied out of 3,588 | Telemetry decoded out of 240 |
| --- | ---: | ---: | ---: | ---: |
| `12345679` | 80 | 18.077 / 18.174 | 3,577 / 3,579 | 235 / 232 |
| `12345678` | 72 | 18.197 / 18.091 | 3,567 / 3,576 | 236 / 227 |
| `8172d36e` | 180 | 18.243 / 17.976 | 3,577 / 3,576 | 239 / 227 |
| `25a91c41` | 52 | 18.161 / 17.891 | 3,567 / 3,575 | 235 / 228 |
| `12345634` | 56 | 18.114 / 18.000 | 3,565 / 3,580 | 239 / 225 |
| `123456cb` | 168 | 18.174 / 18.117 | 3,578 / 3,580 | 240 / 234 |

In these 12 runs the receiver applied 42,897 of 43,056 scheduled RC updates. The longest interval between completed RC decodes was 21.077 ms. There were no TX fill deadline misses. Warm telemetry was 1,424 of 1,440 windows. After reset it was 1,373 of 1,440. Of 39 receiver reply errors in the reset pass, 35 were `Q7` (serial input during playback) and one was `Qa` (serial input before turnaround). The other three can also indicate late setup. I kept all of them in the results.

### What changed after slot 2,908

The dedicated [fixture guard](../scripts/fixture_guard.h) now drops an RC packet with nonzero CH3 or high CH5 before the channel update and telemetry history. It preserves the raw record. Any rejection fails the run. The guard depends on this experiment's fixed inputs. It can't protect a live aircraft, detect other wrong channels or stop a bad candidate from affecting the timing tracker.

The transmitter now records the ACK bits and a 32-bit FNV-1a checksum over each block of 15 eight-byte packets immediately before modulation. A raw copy of 3,600 packets would take 28,800 bytes, exceeding the 22,304 bytes of static headroom before the radio banks. The checks use 1,440 bytes. Replay regenerates every packet, checks the block checksums and compares each RX payload with the expected bytes including ACK. This helps locate errors upstream of modulation. It doesn't verify the radiated signal or rule out checksum collisions.

Two spare bytes per RX record now identify the decoder path and candidate index. Path 0 includes the ordinary decoder and its repair paths. Paths 1 through 3 indicate the first, wider and full fine-decoder searches. Older captures have no path tag. The host checks both ELF hashes before transmitting and audits the full trace after shutdown.

### USB timing with the guard enabled

I used one pair of images and reset both boards before each run with UID `12345679`. The order was [original](evidence/endurance/guard/1/12345679-reset.log), [shifted](evidence/endurance/guard/2/12345679-shift.log), [shifted](evidence/endurance/guard/3/12345679-shift.log), [original](evidence/endurance/guard/4/12345679-reset.log). Moving the host queries 32 ms earlier puts them half a telemetry interval away from their previous phase. The RF schedule stays the same.

| Query timing | RC applied | Replies attempted | Replies decoded | RX reply errors |
| --- | ---: | ---: | ---: | ---: |
| Original | 7,152 / 7,176 | 467 / 480 | 459 / 480 | 8 |
| 32 ms earlier | 7,150 / 7,176 | 480 / 480 | 480 / 480 | 0 |

All four passed the payload checks. The two shifted runs suggest a way to reduce interference from the test itself. A few milliseconds of host scheduling variation can change the result. Probe lateness ranged from 1.006 to 10.018 ms. There is no evidence here of a comparable improvement in RC delivery.

The onboard TX profile recorded 5.48 to 7.21% utilization on core 0 and about 99.94% on core 1, including busy waits. Minimum free heap was 79,556 bytes. Minimum launch lead was 58.76 µs. Software timeout after the last update was 501 to 504 ms. These measurements cover four bounded bursts on one setup.

### Guarded runs across six UIDs

I used the [first shifted run](evidence/endurance/guard/2/12345679-shift.log) for the original UID and [one shifted run for each of the other five](evidence/endurance/matrix/). That gives each UID equal weight. The first run is also in the timing comparison above.

| UID tail | First update in ms | RC applied out of 3,588 | Replies decoded out of 240 |
| --- | ---: | ---: | ---: |
| `12345679` | 18.201 | 3,575 | 240 |
| `12345678` | 18.219 | 3,575 | 239 |
| `8172d36e` | 18.132 | 3,579 | 238 |
| `25a91c41` | 18.188 | 3,576 | 239 |
| `12345634` | 18.223 | 3,577 | 239 |
| `123456cb` | 18.166 | 3,571 | 240 |

All six caught the opening sync. The receiver applied 21,453 of 21,528 RC updates and the transmitter decoded 1,435 of 1,440 replies, including 72 complete demo battery messages. The transmitter missed no fill deadlines. There were no guard trips, payload mismatches or receiver reply errors in this set.

The median estimated input-to-decode time was 7.70 ms. The longest interval between completed RC decodes was 17.10 ms. RX software timeout took 501 to 505 ms. Fifteen of 1,368 RC slots directly following a telemetry window were missing, compared with 60 of 20,160 other RC slots. The receiver's switch back to listening deserves a closer look. Slot position alone doesn't tell us the cause.

The archive contains 22 full runs including the failed one and three interrupted tests. The longest continuous test lasted 15.36 s. These results don't establish long-term reliability or a probability of accepting a wrong command.

## What the logs establish

- First update starts at the nominal launch of the first sync and ends when the RX software applies channels. It excludes boot, preparation and binding. The first sync can supply the acquisition timestamp without appearing in the packet trace. The RC count uses all scheduled RC slots after that sync, including the first opportunities the receiver misses while locking.
- Replay reconstructs each slot from the nonce and hop index, checks CRC, sync bytes, the fixture's RC fields and the RX update counter. A half-slot timestamp error makes slot assignment ambiguous, so replay rejects a 2 ms or larger discrepancy against either sync or adjacent records. The sync payload carries only the low two UID bytes. The compiled RX label, TX command echo, image hashes and sustained hopping provide the rest of the evidence. There was no over-the-air binding attempt.
- Telemetry delivery uses **all scheduled windows** as the denominator. The receiver can skip a window, or flag an error after sending enough of the packet for the TX to decode it. Don't subtract reported errors from received packets. The battery frames contain test data.
- Decode latency estimates combine TX input age, nominal time to the delimiter and RX processing time. They exclude stick sampling and physical outputs. Timestamp residuals are differences between RX packet spacings and nominal slot spacings. The timeout is the RX software's transition to lost after the burst. No servo outputs were enabled.

## Firmware and stop tests

The dedicated RX image puts its 3,840 × 20 byte trace in external PSRAM. RF buffers and SIMD decoding stay in internal SRAM. The TX fixture has a 17 s task watchdog to cover setup and the 15.36 s schedule. It polls for a stop byte at each listening slot and checks die temperature before the burst and at each hop sequence boundary. The host checks RX temperature before launch and four times during the burst. The 60 °C stop is a bench guard used in the earlier tests. Neither sensor measures radiated power.

On the first cold start at `90527e0`, reading temperature before PHY startup caused an interrupt watchdog reset. The backtrace led to `temperature_sensor_ll_get_raw_value`. The current build reads the sensor after radio initialization and before the first burst. The [first](evidence/endurance/cancel.log) and [second](evidence/endurance/cancel-reset.log) stop tests both returned Xtensa newlib `-ECANCELED` (-140) after 225 uplinks. Those are partial schedules, excluded from the delivery counts. A [host interruption test](evidence/endurance/guard/interrupt.log) sent SIGTERM after the first active temperature sample. The host confirmed RX shutdown and TX cancellation after 840 uplinks. The zero-frame error path was reviewed in source. It wasn't forced on a live board.

## Reproduce

From the repository root, offline replay needs Python 3. The separate digital tests need a C compiler and the [pinned upstream sources](upstream.md) for the upstream comparison.

```sh
python3 scripts/endurance_report.py docs/evidence/endurance
python3 tests/check_endurance.py
scripts/long_uid.sh
scripts/long_uid.sh --sanitize
scripts/upstream_test.sh --self-check
```

[The digital test](../tests/long_uid.c) compares the packet generator against a stateful reference. It covers 272 synthetic UID tails, then four independent runs just over 24 simulated hours each with even and odd UIDs and telemetry on and off. Across both phases it checks 90,593,280 slots and 87,762,240 uplinks. The reference models telemetry reservation and timer arithmetic. The separate upstream test compiles ExpressLRS itself on the host. Neither exercises the radio for a day.

### Run one RF fixture

Use the [bench prerequisites](bench.md) and a shielded or attenuated conducted setup with both boards disconnected from actuators. Set TX and RX to the two serial ports. The commands below flash both boards and transmit a finite test. Use a fresh output directory for each run. Keep the receiver's UID equal to the transmitter's test value.

```sh
set -e
tailhex=12345679
out=$(mktemp -d)
scripts/build.sh endurance
scripts/build_rx4.sh --endurance "$tailhex"
(cd build-endurance && ../.venv/bin/esptool --chip esp32s3 -p "$TX" -b 230400 write-flash @flash_args)
(cd build-rx4-endurance && ../.venv/bin/esptool --chip esp32s3 -p "$RX" -b 460800 write-flash @flash_args)
# Allow the USB interfaces to return after reset.
sleep 2
name="$out/$tailhex-shift"
shasum -a 256 build-endurance/s3link.bin build-endurance/s3link.elf \
  build-rx4-endurance/esp_sdr.bin build-rx4-endurance/esp_sdr.elf > "$name.sha256"
.venv/bin/python scripts/bench4.py --tx "$TX" --rx "$RX" --log "$name.log" \
  --shielded-no-actuators --stop-c 60 --rx-gain 32 --maintenance --prime \
  --fixture --trace --seek --cycle-uid "$tailhex" --shift-probes
python3 scripts/endurance_report.py "$name.log"
```

For the reset control, omit `--shift-probes` and use the suffix `-reset`. For warm TX, omit the suffix and the flag, and keep the already initialized TX running. Allow at least a 3.84 s hop sequence of silence between bursts. Rebuild and flash the RX for each new UID. A run requires a fresh RX and a matching test UID. The host requests an early stop on interruption and checks both boards. If shutdown can't be confirmed, reset both boards before another run.

For the live stop check use the same test images with UID `12345679` and an unused `interrupt.log` path. Copy the image manifest alongside it as `interrupt.sha256`. Reset both boards before running the command.

```sh
cp "$name.sha256" "$out/interrupt.sha256"
.venv/bin/python scripts/check_interrupt.py --tx "$TX" --rx "$RX" \
  --shielded-no-actuators --log "$out/interrupt.log"
```

The earlier standalone cancellation test uses `scripts/check_cancel.py` with the same options and a different log name. It keeps RX replies off and sends a stop 1.28 s after the command. The new host runner requires the current guard and TX input reporting. Replay still supports earlier images.

### Interpretation limits

The startup log can report that the ESP timer is already initialized. NoModem accepts the corresponding ESP-IDF status in `radio_up`. Several logs also include a PHY message that PLL calibration exceeded 2 ms during setup. I've kept the messages in the captures. The TX deadline counter covers buffer fills during transmission and cannot establish PLL lock quality.

These are isolated trials with prepared receivers. I still need a stock 2.4 GHz receiver for interoperability, a physical CRSF input and output capture for end-to-end timing, and a calibrated RF path for power, emissions and sensitivity. To investigate another bad decode, the next useful capture would pair the TX input checksums with raw receiver IQ around the affected slot. The current trace keeps decoded bytes only.

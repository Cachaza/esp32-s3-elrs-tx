# ESP32-S3 ExpressLRS Transmitter

**A 2.4 GHz ExpressLRS transmitter using only the ESP32-S3's Wi-Fi radio.** No SX1280 or external RF module required.

The ESP32-S3 generates the LoRa waveform on board, follows the ExpressLRS hopping sequence and receives telemetry. The computer only starts the test and logs the results over USB.

[![ExpressLRS 4.x bench test. The receiver decoded channel 1 at 988, 2012 and 988 µs. The transmitter received link statistics and a simulated 8.4 V, 77% battery reading.](docs/link.svg)](docs/evidence/fixture4.log#L8-L15)

[Standalone module](docs/module.md) · [Build and flash](docs/bench.md) · [Validation](docs/validation.md) · [Original demo](docs/results.md) · [Raw logs](docs/evidence/) · [Handset interface](docs/handset.md)

> **Bench only.** In [one of the longer tests](docs/endurance.md#a-bad-channel-update-passed-crc), the S3 receiver accepted a packet with the arm bit high while the test generator held it low. Physical outputs were disabled. I reproduced [a possible decoder failure](docs/incident.md) offline. The original cause is still open. Keep tests isolated and disconnect actuators. Do not fly with this firmware.

## Original demo

I tested two ESP32-S3 N16R8 boards at **250 Hz** in **Wide** mode. One sent simulated stick and switch inputs. The other ran each of the receiver builds below.

| Protocol | Receiver firmware | Uplink packets | Telemetry |
| --- | --- | --- | --- |
| ExpressLRS 3.x | [ChiplessLRS](https://github.com/HoarderSam/ChiplessLRS) | 615 captured, all matched byte for byte | Uplink only |
| ExpressLRS 4.x | [villimikko's S3 receiver](https://github.com/villimikko/esp32-s3-elrs-receiver) | 1,662 of 1,800 decoded | 78 of 80 replies decoded (1:16) |

The [two 4.x runs](docs/results.md#final-firmware) include initial sync. The receiver attempted 80 replies across 120 telemetry slots. The 3.x logger sampled alternating slots, so its capture count can't be used to calculate packet loss.

## Repeatability

I tested [six binding UIDs](docs/endurance.md) over 15.36 s per run. In the first twelve runs, the S3 caught the opening sync every time and applied the first update in 17.89 to 18.24 ms. A later run exposed the channel error above. The dedicated endurance build now logs transmitter input checksums, tags the receiver's decoder path and rejects nonzero throttle or arm in this fixed test.

I changed how the S3 receiver listens for the first sync. In [12 paired tests](docs/acquisition.md#paired-results), it caught the opening sync every time and updated the controls in **18.16 to 18.30 ms**. With the original search it took at least 1.28 s and one burst never updated. Both used the same transmitter schedule. This measures startup on the two S3s. The median estimated delay once linked was about 7.5 ms either way.

I ran [60 more 4.x bursts](docs/validation.md) at a lower telemetry receive gain. The S3 receiver reported its first sync at 1.28 s in 57 runs and 2.56 s in three. The transmitter decoded 2,331 of 2,340 attempted replies across 3,600 scheduled windows. The original gain gave only 79 of 160 in a separate sweep. This depends on the setup.

In a separate [28-run startup test](docs/startup.md), the first channel update took a median of 601 ms with extra sync packets and 1,288 ms with the normal schedule. The early mode still had three late starts. It stays optional and only runs on the S3 test fixture.

The [S3 telemetry filter](docs/maintenance.md#transmitter-filter) took at most 139 µs in 12 runs, down from 820 µs in the earlier series. [Preloading the receiver’s tuning values](docs/maintenance.md) also helped on the first burst after a reset. The transmitter decoded 159 of 160 attempted replies with preloading and 140 of 160 without it. Acquisition remains inconsistent. One of 29 longer-series bursts never updated the controls.

The [upstream comparison](docs/upstream.md) checks packet bytes, hopping and telemetry against ExpressLRS source. The [bench tests](docs/validation.md) check timing, missed packets, channel freshness and software timeouts. The [HW-237 notes](docs/hw-237.md) cover the limits of reusing an nRF24 amplifier.

With longer receiver recordings enabled, the S3 applied **99.925% and 99.911% of RC updates** in [two 245.76-second runs](docs/rc-loss.md) at 250 Hz. Each run included 57,408 scheduled RC updates and 3,840 telemetry windows. The transmitter decoded 3,836 replies both times (99.896%), one reply short of my 99.9% target. The [earlier tests](docs/soak.md) cover tuning and reply timing.

The default builds stop after 3.84 seconds. The [standalone bench build](docs/module.md) starts on fresh CRSF input and stops when input expires. It keeps throttle and arm low. The [receiver simulation](docs/upstream.md#4x-acquisition-and-reconnection) includes one reproducible acquisition stall after a burst of lost packets. A physical handset and a stock ExpressLRS receiver still need testing. Range, sustained operation beyond these runs, vehicle failsafe behavior and RF emissions are unverified.

## Quick start

Replay the recorded tests without any hardware. You'll need Git, Python 3 and a C compiler.

```sh
git clone https://github.com/Cachaza/esp32-s3-elrs-tx.git
cd esp32-s3-elrs-tx
scripts/replay.sh
```

To build the transmitter with RF disabled, install [uv](https://docs.astral.sh/uv/) and run these commands from the same directory. The build was tested on Apple Silicon macOS with Xcode command line tools.

```sh
scripts/setup.sh
scripts/test.sh
scripts/build.sh bridge-dry
```

The [bench guide](docs/bench.md) covers USB port selection, flashing both boards, running the RF tests and using the serial console.

## How it works

At 250 Hz, each slot lasts 4 ms. The [LoRa waveform](main/wave.c) takes 3.328 ms and would occupy 520 KiB of memory. The [transmitter](main/app.c) streams it in nine pieces through three 64 KiB buffers, refilling one while another plays.

With 4.x telemetry enabled, the S3 switches to receive mode every 16th slot. It [decodes the reply](main/telemetry.c) and reassembles the fragments into CRSF messages.

## Contributing

I'm looking for help testing a stock 2.4 GHz SX1280 receiver and [CRSF input from a FlySky FS-i6 running Grin FlySky](docs/handset.md). If you try it, please [open an issue](https://github.com/Cachaza/esp32-s3-elrs-tx/issues) with your hardware, firmware version, settings and [test logs](docs/bench.md#sharing-results). PRs are welcome.

## Credits and license

Built on [NoModem](https://github.com/jonathanmuller/NoModem), [c3-elrs-rx](https://github.com/misaelzapata/c3-elrs-rx) and [a2chub's ESP32-C5 transmitter](https://github.com/a2chub/elrs-sdr-tx-esp32c5). See the [research notes](docs/radio-research.md) and [full credits](THIRD_PARTY.md).

I used Codex, Claude and Gemini for this project. This is an independent experiment, unaffiliated with ExpressLRS.

[GPL-3.0-or-later](LICENSE) for the original code. [Third-party licenses](THIRD_PARTY.md) apply to dependencies, including the AGPL runtime.

# ESP32-S3 bench guide

[Project overview](../README.md) · [Test results](results.md) · [Handset wiring](handset.md) · [Console commands](#console)

Start with the dry build. It omits the radio driver. For RF tests, use a shielded enclosure or an attenuated conducted connection with no vehicle or actuators attached.

The [longer test](endurance.md#a-bad-channel-update-passed-crc) uncovered a CRC-valid channel error with the arm bit set. Use the guarded test images for the new experiments. The guard relies on known test inputs and cannot validate live controls.

## Radio settings

The tests for [ExpressLRS 3.6.4](https://github.com/ExpressLRS/ExpressLRS/tree/b61c9e24305b2f80046a5e0b3c4edf56c4f059a3) and [the 4.x revision I tested](https://github.com/ExpressLRS/ExpressLRS/tree/ae3e588bd24490777c651413b37b9572468883c5) used Wide switch mode, eight-byte packets and UID-based frequency hopping. The LoRa settings are 250 Hz, SF6, 812.5 kHz bandwidth and long-interleaved 4/8 coding.

- **Controls.** The CRSF parser reads 16 channels. Wide sends four proportional sticks, an arm bit and rotating auxiliary values through CH12. The transmit power field stays at zero.
- **Telemetry.** On 4.x the transmitter listens every 16th slot, acknowledges fragments and reassembles CRSF messages. There's no return telemetry on 3.x.
- **Timing.** The standard commands run at most one sequence of 240 hops. The [endurance fixture](endurance.md) runs four sequences and requires the dedicated TX and RX images. With four slots per hop and 4 ms per slot, that's 960 slots in 3.84 seconds. The radio visits the sync frequency every 80 hops. With telemetry enabled, 60 slots are set aside for replies. Setup takes a little longer.
- **Bench limits.** The driver uses its lowest gain setting. The firmware forces CH3 and CH5 low and stops live scheduling at the first 4 ms slot check more than 16 ms after a valid RC parse. That's one hop. Those channels assume the usual throttle and arm mapping. Check your own mapping before connecting anything.

The [standalone build](module.md) can run continuously on fresh CRSF input. There's no on-air binding wizard, model match, handset configuration menu, dynamic power or listen-before-talk. [Check the signal and pinout](handset.md) before connecting a handset.

### Testing a stock receiver

Use a spare, unconnected 2.4 GHz receiver with matching major version, known UID and model match off. Start on 250 Hz and verify that the receiver is listening on that rate during a sync. A standard receiver in rate search can miss all three syncs in the 3.84 s burst. A no-lock run under unknown scan conditions is inconclusive. Record the initial state, firmware, start offset and first fresh channel output separately from packet loss after acquisition. See the [scan model](upstream.md#stock-rate-scan).

## Setup

The build scripts were tested on an Apple Silicon Mac with Git, the Xcode command line tools, Bash and uv. The scripts fetch [these exact revisions](../sources.lock), install Python 3.12 tools in the project and set up ESP-IDF 6.1.1 under `.local/idf`. Allow several GB for IDF, submodules and builds. The scripts check for changes to tracked upstream files and patch separate copies of the receiver code under `.local`. Run `scripts/fetch.sh --references` only if you also want the survey repositories and PCB files.

### Run the tests and build the firmware

```sh
git clone https://github.com/Cachaza/esp32-s3-elrs-tx.git
cd esp32-s3-elrs-tx
scripts/setup.sh
scripts/test.sh
scripts/replay.sh
scripts/build.sh bridge-dry
scripts/build.sh bridge-rf
scripts/build_rx4.sh
scripts/build_rx.sh
scripts/package.sh
.venv/bin/python -m serial.tools.list_ports -v
```

The optional packaging step creates four local archives under `build-images/`. Each contains the verified component layout and `flash_args`. Extract each in its own directory. Keep the components separate to avoid overwriting intervening flash sectors.

### Flash the transmitter with RF disabled

The commands below assume a TX board with a USB-to-UART bridge and a 115200 baud console. For a TX board connected through the S3 USB Serial/JTAG port use `dry` or `rf` instead of `bridge-dry` or `bridge-rf`. Both receiver builds use native USB. Check which physical board owns each port before flashing. Back up existing contents first. The following commands overwrite the bootloader, partition table and app. They assume an unsecured S3 board. Do not erase all flash.

Run the host tests first to generate the expected bank hashes. The optional pad test drives GPIO17. Omit `--gpio17-disconnected` if anything is wired to it.

```sh
# Substitute the two current paths from the port listing
TX=/dev/cu.YOUR_BRIDGE
RX=/dev/cu.YOUR_NATIVE_USB
(cd build-bridge-dry && ../.venv/bin/esptool --chip esp32s3 -p "$TX" -b 230400 write-flash @flash_args)
# After boot, GPIO17 completely disconnected
.venv/bin/python scripts/board_test.py "$TX" --gpio17-disconnected
```

The bridge had read errors at 921600 and 460800 baud. Flashing worked at 230400 on the bridge and 460800 on native USB.

### Controlled RF

Only proceed inside a shielded or properly attenuated conducted setup with no vehicle or actuators attached. Use the two boards alone, keep GPIO17 disconnected for the simulator, and close serial monitors. Each script opens a new log exclusively. Use a fresh name for each run. Allow the boards to boot before invoking the script.

```sh
(cd build-rx4 && ../.venv/bin/esptool --chip esp32s3 -p "$RX" -b 460800 write-flash @flash_args)
(cd build-bridge-rf && ../.venv/bin/esptool --chip esp32s3 -p "$TX" -b 230400 write-flash @flash_args)
.venv/bin/python scripts/bench4.py --tx "$TX" --rx "$RX" --shielded-no-actuators --fixture --log .local/new4.log
```

The 4.x fixture injects CRC-valid controls at 200 Hz over hardware UART1 loopback. The RX reports three channel snapshots, returns stats and generates a synthetic battery. The script disables replies and demo mode on exit. If interrupted, reset both boards before continuing. RX boots listening with replies off. TX boots idle. For built-in controls and stats only replace `--fixture` with `--telemetry`. Omit both for the uplink-only experiment.

To repeat the 3.x test, replace only the RX image and wait for native USB to return. Recheck the port name. Restore the 4.x image afterward to use the 4.x script.

```sh
(cd build-rx && ../.venv/bin/esptool --chip esp32s3 -p "$RX" -b 460800 write-flash @flash_args)
.venv/bin/python scripts/bench.py --tx "$TX" --rx "$RX" --shielded-no-actuators --log .local/new3.log
```

### Instrumented validation

The [results and measurement definitions](validation.md) distinguish the original firmware, the gain campaign and the final instrumented builds. The final TX uses a serial bridge. Trace mode builds the receiver in its own directory. The regular RX image stays separate. Use the same isolation and disconnected GPIO17 as above.

```sh
scripts/fetch.sh --references
scripts/upstream_test.sh --self-check
scripts/build.sh profile
scripts/build_rx4.sh --trace
(cd build-rx4-trace && ../.venv/bin/esptool --chip esp32s3 -p "$RX" -b 460800 write-flash @flash_args)
(cd build-profile && ../.venv/bin/esptool --chip esp32s3 -p "$TX" -b 230400 write-flash @flash_args)
shasum -a 256 build-profile/s3link.{bin,elf} build-rx4-trace/esp_sdr.{bin,elf} > .local/images.sha256
.venv/bin/python scripts/bench4.py --tx "$TX" --rx "$RX" --shielded-no-actuators --fixture --trace --stop-c 60 --rx-gain 16 --log .local/single.log
python3 scripts/analyze.py --manifest .local/images.sha256 .local/single.log
```

Both new RX builds reject TXOUT and TXSER commands except the read-only TXSERCH? snapshot. The trace fixture starts the upstream software timeout timer without loading any saved pin settings. The profile fixture changes CH1 at 1.92 s and 3.20 s, halfway between successive sync opportunities. Samples at 1.60, 2.56 and 3.52 s plus the measured 330 ms setup offset leave 320 ms or more on either side of each transition. The receiver reports its channel update count and age immediately before each snapshot. Each must advance and stay within the same 16 ms freshness budget used for TX input. The output timer uses the pinned receiver's 5 ms period, with no configured outputs. Allow two ticks beyond the default 500 ms timeout for timer phase and scheduling. Reset both boards after any interrupted command or uncertain shutdown.

```sh
.venv/bin/python scripts/series.py --tx "$TX" --rx "$RX" --shielded-no-actuators --stop-c 60 --out .local/confirm --gains 16 32 32 16 32 16 16 32
python3 scripts/analyze.py --manifest .local/images.sha256 .local/confirm/*.log
```

This balances order and repeats each gain four times to match the sweep. The series adds at least one hop sequence of silence between runs. It records sample failures and stops on a command fault, missing shutdown confirmation or high die readings. The 60 °C stop was chosen as a local experimental guard 5 °C above the observed 55 °C RX reading. It is not a hardware rating. RX is checked before each run and both boards after each run. There is no continuous interlock.

For the earlier schedule use commit `ce7ad64` with its original build paths (`profile` and `build_rx4.sh` without flags). The sweep used `--gains 63 48 32 16 48 16 63 32 32 63 16 48 16 32 48 63`. The repeats used `--gains $(python3 -c 'print("32 "*60)')`. That revision lacks the new update counter and timer. Run the current `scripts/replay.sh` for offline analysis of all archived series. For new evidence, keep the full logs, source commit, local diff, build directory hashes and exact instrument setup. Compare both ELF hashes in trace mode.

For the optional paired comparison and first-update timestamps see [the early sync experiment](startup.md).

## Console

Use LF-terminated ASCII at 115200 baud on the TX console. Send one command and wait for its result. The public fixture UID suffix is `12345679` in lower-case hex. Use the last four bytes of your own six-byte ELRS UID for any other isolated receiver. Match its major version, Wide switch mode, 250 Hz and model match off. The included RX images use the fixture UID. A binding phrase is unnecessary for these tests.

| Command | Behavior |
|---|---|
| `STATUS` | Build flag and fresh channels or stale input |
| `INVERT 1` / `INVERT 0` | Inverted default or normal UART polarity |
| `DRY 4 12345679` | Generate one cycle without transmission |
| `DROP 4 12345679` | Stop simulated input after the first 80 hops to test cutoff |
| `UART 4 12345679` | Require live input, no transmission |
| `SHIELDED TEST 4 12345679` | RF with built-in controls |
| `SHIELDED UART 4 12345679` | RF with real handset input, GPIO17 receive only |
| `SHIELDED TLM 4 12345679` | Built-in controls with telemetry |
| `SHIELDED FIXTURE 4 12345679` | UART simulator with telemetry |
| `SHIELDED CYCLE 4 12345679` | Dedicated [15.36 s fixture](endurance.md#run-one-rf-fixture) only. Use the host script for stop handling and full payload checks. |
| `SHIELDED RADIO 4 12345679` | Live handset with telemetry, actively drives single-wire replies |

`BUILD` prints the TX ELF hash. RF builds also report the telemetry receive index. Set it with `RXGAIN 16` (two decimal digits, 00 to 63). It persists until reset, defaults to 63 and leaves transmit power unchanged. Use the dry image for `BADCRC 4 12345679` and `LOSS 4 12345679`. These inject a stream of bad CRCs after one block and alternating bad records respectively.

Replace 4 with 3 only for DRY, DROP, UART, SHIELDED TEST or SHIELDED UART. The RF commands are absent in dry builds. `rc=-61` means missing or stale input. `rc=-62` indicates a timing failure. Inspect the result code even when `misses=0`, which only describes refill checks.

## Implementation

The transmit path runs through the [packet encoder](../main/link.c), [waveform generator](../main/wave.c) and [radio scheduler](../main/app.c). The [CRSF interface](../main/handset.c) and [telemetry decoder](../main/telemetry.c) are separate.

### Fitting a packet into the S3

A 250 Hz slot lasts 4 ms. One packet takes 3.328 ms, or 133,120 samples at 40 MS/s. At four bytes per I/Q pair, a full waveform needs 520 KiB. The S3 streams it in nine pieces through three 64 KiB playback banks. While one bank is playing, the firmware refills another. Each bank switch takes 84 CPU cycles. The generator skips the corresponding 14 samples so the rest of the packet stays on time.

[NoModem](https://github.com/jonathanmuller/NoModem) provides the radio driver and timing. The build makes a copy of the driver and expands its PLL cache from 4 entries to 84. That's 80 uplink frequencies plus four extra settings for the 4 MHz receive offset. The waveform uses the same amplitude of 200 counts as [esp32-sdr-trx](https://github.com/jochenhammes/esp32-sdr-trx/tree/6de35a5138c8f6d7bf6af2b6c8dd0c99342e72f0). Output power has not been measured.

### Listening for the reply

One core handles the radio. The other reads the UART and decodes telemetry after capture. The S3 starts recording 750 µs into a reply slot and takes 1.6 ms of samples at 16 MS/s. A quarter-rate mixer and a four-tap sum bring that down to 2 MS/s. The short filter saves processing time at the expense of adjacent-channel rejection.

The receiver path uses [c3-elrs-rx](https://github.com/misaelzapata/c3-elrs-rx) for LoRa tracking and [a2chub's C5 transmitter](https://github.com/a2chub/elrs-sdr-tx-esp32c5) for OTA4 telemetry and reference encoding. [ChiplessLRS](https://github.com/HoarderSam/ChiplessLRS) provided the 3.x logger and blind decoder, and [villimikko's S3 receiver](https://github.com/villimikko/esp32-s3-elrs-receiver) provided the 4.x test firmware and reference symbols. [ESP-SDR](https://github.com/ESPARGOS/esp-sdr) and the PCB designs in [ExpressLRS-Hardware](https://github.com/ExpressLRS/ExpressLRS-Hardware) served as references.

The transmitter uses private PHY functions in the pinned version of [ESP-IDF](https://github.com/espressif/esp-idf). Leave Wi-Fi, Bluetooth and PSRAM off on the transmitter.

See [third-party credits and licenses](../THIRD_PARTY.md) for the individual components.

## Sharing results

Include the board revision, receiver firmware version, packet rate, telemetry ratio, isolation method, time to sync and packet counts. Failed runs are useful too. Remove binding phrases, device identifiers, private paths and unrelated serial output before sharing logs.

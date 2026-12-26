# Native ESP32-S3 ExpressLRS bench transmitter

Two ESP32-S3 N16R8 boards exchanged frequency-hopping 2.4 GHz ExpressLRS packets through their internal radios. The transmitter generates I/Q locally. A second S3 decoded 3.x and 4.x uplinks in separate experiments and returned 4.x link statistics and demo sensor data. The Mac starts each run and collects logs. It does not stream RF samples.

**Bench only. Keep both boards isolated and free of actuators.** Neither a stock receiver nor the physical FS-i6 was connected. The tests do not establish operating range, safe failsafe behavior, spectral compliance, continuous reliability or suitability for flight.

- [Measured results and experiments](docs/results.md) · [Raw logs](docs/evidence/) · [Prior research](docs/radio-research.md)
- [Grin FlySky connection and verification](docs/handset.md) · [Pinned sources](sources.lock)
- [Protocol](main/link.c) · [I/Q waveform](main/wave.c) · [Radio scheduling](main/app.c) · [CRSF](main/handset.c) · [Telemetry](main/telemetry.c)

## What we measured

In two 3.84-second 4.x runs the receiver validated **1,662 of 1,800 uplinks** including acquisition. The transmitter decoded **78 of 80 attempted replies** across 120 scheduled receive windows. All four reconstructed battery messages contained demo data. The 3.x logger captured 615 packets over two runs. Every logged payload matched the expected bytes, but acquisition took up to 2.56 seconds and the logger sampled alternating slots. See the [test conditions and failures](docs/results.md) before interpreting these numbers.

## Who built this

[@Cachaza](https://github.com/Cachaza) proposed the project, connected the boards and provided the isolated bench. **OpenAI Codex** wrote the firmware and test tools, ran the builds, flashing and measurements, and prepared the documentation. **Anthropic Claude** researched prior work and independently reviewed the implementation. Claude caught a GPIO routing error that prevented handset replies. Codex reproduced it on the board, corrected it and verified both polarities. The physical handset remains untested.

This independent experiment builds on [other developers’ radio and protocol work](THIRD_PARTY.md). It is unaffiliated with the ExpressLRS project.

## What works

The firmware implements Wide, eight-byte packets, 250 Hz LoRa, SF6, 812.5 kHz bandwidth and long-interleaved 4/8 coding. It targets [ExpressLRS 3.6.4](https://github.com/ExpressLRS/ExpressLRS/tree/b61c9e24305b2f80046a5e0b3c4edf56c4f059a3) and [the pinned 4.x tree](https://github.com/ExpressLRS/ExpressLRS/tree/ae3e588bd24490777c651413b37b9572468883c5). Both transmit sticks and switches with UID-based hopping. Version 4 also supports 1:16 telemetry, fragment acknowledgments and CRSF reassembly.

Each command runs at most one 240-hop sequence. Four 4 ms slots per hop give 960 slots over 3.84 seconds. Sync visits occur every 80 hops. Telemetry replaces 60 slots with receive windows. The firmware limits driver gain to its lowest step, forces CH3 and CH5 low and stops live input after one hop dwell (16 ms) without valid RC. These channel choices assume the usual throttle and arm mapping. They cannot protect an arbitrary model. Link setup takes additional time.

There is no continuous mode, on-air binding wizard, model match, handset configuration menu, dynamic power, listen-before-talk or 3.x return telemetry. It parses 16 CRSF channels. Wide sends four proportional sticks, an arm bit and rotating auxiliary values through CH12. The prototype reserves the power field as zero. It does not implement a full ExpressLRS module.

## Reproduce locally

Tested on Apple Silicon macOS with Git, Xcode command line tools, Bash and uv. Run from this directory. The scripts fetch exact commits, install Python 3.12 tools in the project and use ESP-IDF 6.1.1 under `.local/idf`. Allow several GB for IDF, submodules and builds. Startup checks reject changed tracked upstream sources. The receiver builds patch copies under `.local`. Run `scripts/fetch.sh --references` only if you also want the survey repositories and PCB files.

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

The TX board used its USB-to-UART bridge at 115200 baud. For a TX board connected through the S3 USB Serial/JTAG port use `dry` or `rf` instead of `bridge-dry` or `bridge-rf`. Both capture firmwares use native USB. Check which physical board owns each port before flashing. Back up existing contents first. The following commands overwrite the bootloader, partition table and app. They assume an unsecured S3 board. Do not erase all flash.

```sh
# Substitute the two current paths from the port listing
TX=/dev/cu.YOUR_BRIDGE
RX=/dev/cu.YOUR_NATIVE_USB
(cd build-bridge-dry && ../.venv/bin/esptool --chip esp32s3 -p "$TX" -b 230400 write-flash @flash_args)
# After boot, GPIO17 completely disconnected
.venv/bin/python scripts/board_test.py "$TX" --gpio17-disconnected
```

The bridge had read errors at 921600 and 460800 baud. 230400 worked for the required region. Native USB used 460800. The dry target omits the radio driver. Its optional pad test drives a disconnected pin. Omit the flag if anything is wired to it. Run the host tests first to generate the expected bank hashes.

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

### Console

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
| `SHIELDED RADIO 4 12345679` | Live handset with telemetry, actively drives single-wire replies |

Replace 4 with 3 only for DRY, DROP, UART, SHIELDED TEST or SHIELDED UART. The RF commands are absent in dry builds. `rc=-61` means missing or stale input. `rc=-62` indicates a timing failure. Inspect the result code even when `misses=0`, which only describes refill checks.

## Implementation and credits

[NoModem](https://github.com/jonathanmuller/NoModem) supplies the S3 radio driver and timing primitives. CMake expands the PLL cache in a generated copy from four entries to 84 for 80 uplink frequencies plus four extra local oscillator settings for the 4 MHz receive offset. Three fixed 64 KiB banks rotate as nine playback segments. The waveform spans 133120 sample times at 40 MS/s, or 3328 µs per packet. Each 84-cycle bank transition skips 14 samples while preserving the waveform timeline. Tables use 200-count amplitude following [esp32-sdr-trx](https://github.com/jochenhammes/esp32-sdr-trx/tree/6de35a5138c8f6d7bf6af2b6c8dd0c99342e72f0). Gain and amplitude have no calibrated mapping to power here.

The radio task runs on one core. The other processes UART and delayed telemetry decoding. A 1.6 ms capture beginning 750 µs into the reply slot samples at 16 MS/s. A quarter-rate mixer and four-tap sum reduce it to 2 MS/s. The short filter trades adjacent-channel rejection for processing time. [c3-elrs-rx](https://github.com/misaelzapata/c3-elrs-rx) provides LoRa tracking. [a2chub's C5 TX](https://github.com/a2chub/elrs-sdr-tx-esp32c5) contributes OTA4 telemetry and reference encoding. The RF scheduler and waveform generation here run on the S3.

[ChiplessLRS](https://github.com/HoarderSam/ChiplessLRS) supplies the 3.x logger and blind decoder. [villimikko's S3 receiver](https://github.com/villimikko/esp32-s3-elrs-receiver) supplies the 4.x fixture and reference symbols. [ESP-SDR](https://github.com/ESPARGOS/esp-sdr) was a receive reference. [ExpressLRS-Hardware](https://github.com/ExpressLRS/ExpressLRS-Hardware) supplies reference PCB designs. This standalone [ESP-IDF](https://github.com/espressif/esp-idf) project uses private PHY functions tied to the pinned revision. Leave Wi-Fi, Bluetooth and PSRAM off on TX.

## Contributing

The most useful replication is an isolated test with a stock SX1280 receiver. Please report the board revision, firmware version, rate, telemetry ratio, isolation method, acquisition time and packet counts. Include failed runs. Remove real binding phrases, device identifiers, private paths and unrelated serial output from any shared logs. Keep vehicle and actuator connections off the bench.

## License

Original project code is available under the [GNU GPL v3 or later](LICENSE). See [third-party credits and licenses](THIRD_PARTY.md) for dependencies, including the AGPL-licensed runtime. This release distributes source only.

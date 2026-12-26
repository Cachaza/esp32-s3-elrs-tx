# ExpressLRS transmitter for the ESP32-S3

I'm building an ExpressLRS transmitter for my FlySky FS-i6 using the ESP32-S3's built-in 2.4 GHz radio. So far I've got it sending simulated stick movements at 250 Hz to a second ESP32-S3 and receiving telemetry back. Neither board needs an SX1280.

A while ago I flashed my FlySky with [Grin FlySky](https://github.com/sergegrin/grin_fly_sky) and used a Raspberry Pi Pico to connect it to my Mac as a USB joystick. Now I'd quite like to get a tiny whoop and use the same radio to fly it.

ExpressLRS seems to be pretty much the standard in FPV nowadays and Grin FlySky already supports CRSF, so all I had to do was buy an external module.

The thing is, I'm cheap. I also had two ESP32-S3s lying around.

I'd seen people using an ESP32 as an [ExpressLRS receiver](https://github.com/HoarderSam/ChiplessLRS). Then I came across [villimikko's receiver](https://github.com/villimikko/esp32-s3-elrs-receiver), which can even send telemetry back. If one ESP32 could do that, could I use the other one to send the stick movements in the first place?

I used Codex and Claude to put this together.

## What I got back

I plugged both boards into my Mac. The FlySky is still sitting on my desk, so for now the first ESP32 simulates me moving a stick all the way to one side and back again. It generates the waveform on the chip and sends it over the air. The Mac just starts the test and collects the logs.

On the second ESP32 I could see [channel 1 go from 988 µs to 2012 µs and back to 988 µs](docs/evidence/fixture4.log#L8-L10). The other sticks stayed put.

The bit I quite like is that I also got a battery reading back. Apparently I have 77% battery left on a drone I haven't bought yet. I used [sample data from the receiver](docs/evidence/fixture4.log#L12) to check that the transmitter could put the telemetry message back together.

**This is an experimental bench build. Each run lasts just 3.84 seconds.** I haven't connected the FlySky or tried a commercial receiver yet. I still need to check range, failsafe behavior, spectral compliance and how reliably it runs for longer periods. Keep the boards isolated, with no vehicle or actuators connected. Don't fly with this.

## What I measured

Both boards are ESP32-S3 N16R8s. I tried two different receiver projects on the second board.

- **ExpressLRS 4.x with [villimikko's receiver](https://github.com/villimikko/esp32-s3-elrs-receiver)**. Across [two runs](docs/results.md#final-firmware), the receiver decoded 1,662 of 1,800 uplink packets, including the time it took to sync. It tried to reply in 80 of the 120 telemetry slots. The transmitter decoded 78 of those replies and put together four complete battery messages.
- **ExpressLRS 3.x with [ChiplessLRS](https://github.com/HoarderSam/ChiplessLRS)**. I got 615 packets across two runs. Every byte matched what I expected. The logger sampled alternating slots and took up to 2.56 seconds to sync, so I can't tell you the packet loss from those numbers. I only tested telemetry on 4.x.

I've included the [raw logs](docs/evidence/), [test conditions and results](docs/results.md) and [notes on the radio projects I looked at](docs/radio-research.md). You can check the captures yourself with `scripts/replay.sh` without plugging in a board.

## Which ExpressLRS settings work?

So far I've only tried one mode. For both [ExpressLRS 3.6.4](https://github.com/ExpressLRS/ExpressLRS/tree/b61c9e24305b2f80046a5e0b3c4edf56c4f059a3) and [the 4.x revision I tested](https://github.com/ExpressLRS/ExpressLRS/tree/ae3e588bd24490777c651413b37b9572468883c5) I used Wide switch mode, eight-byte packets and UID-based frequency hopping. The LoRa settings are 250 Hz, SF6, 812.5 kHz bandwidth and long-interleaved 4/8 coding.

- **Controls.** The CRSF parser reads 16 channels. Wide sends four proportional sticks, an arm bit and rotating auxiliary values through CH12. The transmit power field stays at zero.
- **Telemetry.** On 4.x the transmitter listens every 16th slot, acknowledges fragments and reassembles CRSF messages. There's no return telemetry on 3.x.
- **Timing.** Each command runs at most one sequence of 240 hops. With four slots per hop and 4 ms per slot, that's 960 slots in 3.84 seconds. The radio visits the sync frequency every 80 hops. With telemetry enabled, 60 slots are set aside for replies. Setup takes a little longer.
- **Bench limits.** The driver uses its lowest gain setting. The firmware forces CH3 and CH5 low and cuts off live transmission after 16 ms without valid RC input. That's one hop. Those channels assume the usual throttle and arm mapping. Check your own mapping before connecting anything.

There's no continuous mode, on-air binding wizard, model match, handset configuration menu, dynamic power or listen-before-talk. If you're interested in the FlySky side, I've written down [what I still need to check before wiring it up](docs/handset.md).

## Trying it yourself

I used an Apple Silicon Mac with Git, the Xcode command line tools, Bash and uv. The scripts fetch [these exact revisions](sources.lock), install Python 3.12 tools in the project and set up ESP-IDF 6.1.1 under `.local/idf`. Allow several GB for IDF, submodules and builds. The scripts check for changes to tracked upstream files and patch separate copies of the receiver code under `.local`. Run `scripts/fetch.sh --references` only if you also want the survey repositories and PCB files.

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

I used the USB-to-UART bridge on the TX board at 115200 baud. For a TX board connected through the S3 USB Serial/JTAG port use `dry` or `rf` instead of `bridge-dry` or `bridge-rf`. Both receiver builds use native USB. Check which physical board owns each port before flashing. Back up existing contents first. The following commands overwrite the bootloader, partition table and app. They assume an unsecured S3 board. Do not erase all flash.

```sh
# Substitute the two current paths from the port listing
TX=/dev/cu.YOUR_BRIDGE
RX=/dev/cu.YOUR_NATIVE_USB
(cd build-bridge-dry && ../.venv/bin/esptool --chip esp32s3 -p "$TX" -b 230400 write-flash @flash_args)
# After boot, GPIO17 completely disconnected
.venv/bin/python scripts/board_test.py "$TX" --gpio17-disconnected
```

I got read errors on the bridge at 921600 and 460800 baud, so I used 230400 for flashing and 460800 on native USB. The dry target omits the radio driver. Its optional pad test drives a disconnected pin. Omit the flag if anything is wired to it. Run the host tests first to generate the expected bank hashes.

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

## How it works and what I built on

If you want to poke around the code, I'd start with the [packet encoder](main/link.c), [waveform generator](main/wave.c) and [radio scheduler](main/app.c). The [CRSF interface](main/handset.c) and [telemetry decoder](main/telemetry.c) are separate.

### Fitting a packet into the S3

At 250 Hz I have 4 ms per slot. One packet takes up 3.328 ms of that, or 133,120 samples at 40 MS/s. Each I/Q pair takes four bytes, so I can't fit the whole thing into the three 64 KiB playback banks at once, so the S3 plays it in nine pieces. While one bank is playing, the firmware refills another. Each bank switch takes 84 CPU cycles. The generator skips the corresponding 14 samples so the rest of the packet stays on time.

I used [NoModem](https://github.com/jonathanmuller/NoModem) for the radio driver and timing. The build makes a copy of the driver and expands its PLL cache from 4 entries to 84. That's 80 uplink frequencies plus four extra settings for the 4 MHz receive offset. I used the same amplitude of 200 counts as [esp32-sdr-trx](https://github.com/jochenhammes/esp32-sdr-trx/tree/6de35a5138c8f6d7bf6af2b6c8dd0c99342e72f0). I haven't measured how that translates to output power.

### Listening for the reply

One core handles the radio. The other reads the UART and decodes telemetry after capture. The S3 starts recording 750 µs into a reply slot and takes 1.6 ms of samples at 16 MS/s. A quarter-rate mixer and a four-tap sum bring that down to 2 MS/s. The short filter saves processing time at the expense of adjacent-channel rejection.

I used [c3-elrs-rx](https://github.com/misaelzapata/c3-elrs-rx) for LoRa tracking and [a2chub's C5 transmitter](https://github.com/a2chub/elrs-sdr-tx-esp32c5) for OTA4 telemetry and reference encoding. [ChiplessLRS](https://github.com/HoarderSam/ChiplessLRS) provided the 3.x logger and blind decoder, and [villimikko's S3 receiver](https://github.com/villimikko/esp32-s3-elrs-receiver) provided the 4.x test firmware and reference symbols. I also used [ESP-SDR](https://github.com/ESPARGOS/esp-sdr) and the PCB designs in [ExpressLRS-Hardware](https://github.com/ExpressLRS/ExpressLRS-Hardware) as references.

The transmitter uses private PHY functions in the pinned version of [ESP-IDF](https://github.com/espressif/esp-idf). Leave Wi-Fi, Bluetooth and PSRAM off on the transmitter.

This is an independent project. I'm not affiliated with ExpressLRS. I've listed the [upstream projects and their licenses](THIRD_PARTY.md) separately.

## What's next

I'll probably end up buying the module anyway. I'd like to see those numbers change when I actually move the stick on my FlySky. I also want to try the transmitter with a commercial ExpressLRS receiver, possibly the one in a tiny whoop.

If you've got an ESP32-S3 and a spare 2.4 GHz SX1280 receiver, I'd love to hear whether you can get them talking. Feedback and PRs are more than welcome.

If you try it, please include the board revision, receiver firmware version, packet rate, telemetry ratio, how you isolated the setup, how long it took to sync and the packet counts. I'm just as interested in the runs where it didn't work. Please remove binding phrases, device identifiers, private paths and unrelated serial output before sharing logs.

## License

Original project code is available under the [GNU GPL v3 or later](LICENSE). See [third-party credits and licenses](THIRD_PARTY.md) for dependencies, including the AGPL-licensed runtime. This release distributes source only.

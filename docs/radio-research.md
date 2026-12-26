# Preliminary ESP32-S3 native RF research

> This survey predates the board tests. The implemented prototype used NoModem streaming and 250 Hz LoRa first, because both local receiver fixtures could test that mode. The F500 proposal and duty-cycle estimates below describe alternatives. See the [actual design](../README.md) and [measurements](results.md).

Date: 2026-12-26. Sources were read at the pinned commits linked below. No hardware was used and none of this code was built or run here, so every RF result is the linked author's own measurement. **[source]** means I read it in code, **[author]** means the author measured it, **[inference]** is my conclusion.

## Verdict

**It is feasible, and most of it already exists.** The S3 can play arbitrary I/Q through its Wi-Fi transmitter and capture raw I/Q. An S3 with no radio chip already sends ExpressLRS packets that a stock ELRS radio accepts, as receiver telemetry. An ESP32-C5 with no radio chip already works as the ELRS *transmitter* against a stock SX1280 receiver. I found no published ELRS transmitter on the S3.

**Recommended path**

1. Start from [villimikko/esp32-s3-elrs-receiver](https://github.com/villimikko/esp32-s3-elrs-receiver/tree/f4dd4d6b012d3644190cdb3b394516d156373984) v0.3.2 (GPL-3.0, ESP-IDF 6.2). Reuse its S3 radio code and waveform generators, and swap the receiver role for a transmitter scheduler.
2. First target **F500 FLRC with telemetry off**. A packet fits one SRAM buffer, so there are no seams and no per-symbol deadlines.
3. Then add **250 Hz LoRa** (SF6, 812.5 kHz), then telemetry receive.
4. Port into the ExpressLRS tree last. Its toolchain is the largest unknown (blocker 3).

`ChiplessLRS`, `c3-elrs-rx` and `esp-sdr` in `upstream/` are **receive-only** and are not a transmit base.

## What the S3 hardware does

| Item | Finding | Evidence |
|---|---|---|
| TX engine | `0x60033D64`: bit 31 run, bit 18 done, bit 15 rate (0 = 40, 1 = 80 MS/s), bits 13:0 count | [eSpDR issue 3](https://github.com/h0m3us3r/eSpDR/issues/3), [zsdr registers](https://github.com/cyber-murmel/zsdr/blob/164626ec54802c204e0a940fd8e84a3b22674f70/doc/dev/_registers-esp32s3/10-dump-and-dac-engine.md) |
| Sample format | One 32-bit word: I in 9:0, Q in 19:10, signed 10-bit. 32-bit accesses only | same |
| Buffer | 64 KiB bank, about 16384 words: 409.6 us at 40 MS/s, 204.8 us at 80 MS/s | same |
| Bank grant | `0x600C101C[3:0]`: 4 = bank `0x3FCD0000`, 2 = `0x3FCC0000`, 1 = `0x3FCB0000` | [NoModem driver](https://github.com/jonathanmuller/NoModem/blob/9d2c0de44b8a285ef93622aacff0a7deec94aa25/components/common/esp_sdr/src/esp_sdr_tx.c) **[source]** |
| Required step | After keying the PHY tone, clear bit 18 of `0x60006040/44/4C`. Otherwise only a carrier radiates | [esp32-iq-tx](https://github.com/whstudio123/esp32-iq-tx/tree/cf88cb6ab367c9db44d5af81d85923cfc883751e), eSpDR issue 3 |
| RX engine | `0x60033D5C`, 16/40/80 MS/s, up to 16380 samples per snapshot | zsdr registers, local `upstream/esp-sdr` |
| Duplex | One front end, so half duplex. RX/TX switch about 143 to 158 us without a retune | [zsdr transmit](https://github.com/cyber-murmel/zsdr/blob/164626ec54802c204e0a940fd8e84a3b22674f70/doc/samples/transmit.md) **[author]** |
| Fast hop | About 0.1 ms by reusing each channel's PLL capacitor code, with a lock check | [`s3_quick_tune`](https://github.com/villimikko/esp32-s3-elrs-receiver/blob/f4dd4d6b012d3644190cdb3b394516d156373984/firmware/main/targets/esp32s3/receiver.c#L298) **[source, author]** |

### Conflicting public claims

Early notes say only bank 2 can play and that there is no loop mode, which would cap a clean frame at 409.6 us. Later code contradicts both:

- **Several banks work.** NoModem plays three banks in turn with a fixed 84-cycle seam (14 samples, 350 ns at 40 MS/s): [seam](https://github.com/jonathanmuller/NoModem/blob/9d2c0de44b8a285ef93622aacff0a7deec94aa25/components/common/esp_sdr/include/esp_sdr/esp_sdr_tx.h#L51), [fire code](https://github.com/jonathanmuller/NoModem/blob/9d2c0de44b8a285ef93622aacff0a7deec94aa25/components/common/esp_sdr/src/esp_sdr_tx.c#L247).
- **Gapless streaming works.** zsdr holds bit 19 to loop, fills the idle bank and flips the bank grant: [`zsdr_tx_dac.c`](https://github.com/cyber-murmel/zsdr/blob/164626ec54802c204e0a940fd8e84a3b22674f70/lib/zsdr/src/zsdr_tx_dac.c). A real SX1280 decoded the long LoRa frames it sent.
- **Still true:** do not write the bank that is playing. 4 to 12 % of the words were wrong when the CPU did ([design notes](https://github.com/jochenhammes/esp32-sdr-trx/blob/6de35a5138c8f6d7bf6af2b6c8dd0c99342e72f0/docs/research/DESIGN-IQ-TX.md)).

Buffer length is therefore not a blocker for LoRa.

## Projects

| Project | Chip and direction | Value here |
|---|---|---|
| [villimikko/esp32-s3-elrs-receiver](https://github.com/villimikko/esp32-s3-elrs-receiver/tree/f4dd4d6b012d3644190cdb3b394516d156373984) | S3, RX and telemetry TX | **Best base.** Ten ELRS modes, LoRa and FLRC. The RomanLut repository is a fork; its S3 files that I compared are identical |
| [a2chub/elrs-sdr-tx-esp32c5](https://github.com/a2chub/elrs-sdr-tx-esp32c5/tree/65286c619c1efa6b2a251c16d9a66c7f63be3550) | C5, ELRS F1000 **transmitter** | **Best protocol reference**: scheduler, sync, FLRC seeds, failsafe, host tests. Its radio layer is C5-only |
| [cyber-murmel/zsdr](https://github.com/cyber-murmel/zsdr/tree/164626ec54802c204e0a940fd8e84a3b22674f70) | S3 and others, RX/TX | Gapless TX, and packet-error tests against a real SX1280. Zephyr |
| [NoModem](https://github.com/jonathanmuller/NoModem/tree/9d2c0de44b8a285ef93622aacff0a7deec94aa25) | S3, LTE RX/TX | Cycle-timed multi-bank TX, memory guards, 18-step gain table. AGPL-3.0 repository |
| [whstudio123/esp32-iq-tx](https://github.com/whstudio123/esp32-iq-tx/tree/cf88cb6ab367c9db44d5af81d85923cfc883751e) | S3 and S31, TX | Smallest clean TX example, good for a first tone test |
| [offcats/esp32-bare-lora](https://github.com/offcats/esp32-bare-lora) | S3 to S3 | Own framing at SF5 / 2 MHz, not ELRS. Few snapshots decode (1/20 to 7/20) |
| [jochenhammes/esp32-sdr-trx, `research/iq-tx`](https://github.com/jochenhammes/esp32-sdr-trx/tree/6de35a5138c8f6d7bf6af2b6c8dd0c99342e72f0) | S3, TX | Best calibration data: filter, image, clipping, LoRa gating loss |
| [esp32s3-classic-bt](https://github.com/yu1745/esp32s3-classic-bt) | S3, RX/TX | Independent proof of a slotted, hopping two-way link |
| [ESP-SDR](https://github.com/ESPARGOS/esp-sdr) | RX | Capture foundation. No I/Q transmit path found in the local copy |
| [ChiplessLRS](https://github.com/HoarderSam/ChiplessLRS), [c3-elrs-rx](https://github.com/misaelzapata/c3-elrs-rx), [elrs-s3](https://github.com/jsky2530/elrs-s3), [NoLoRa-2.4](https://github.com/P1R4N351/NoLoRa-2.4) | RX | Receive only. Useful as decoder cross-checks |
| [esp32-chipless-lora](https://github.com/its-nd64/esp32-chipless-lora), [FunSDR](https://github.com/biemster/FunSDR) | TX | Not useful here: the first is up to 500 kHz with no licence, the second sends only a truncated LoRa prefix |

## Interoperability evidence

All **[author]**, mostly one board at short range.

- **S3 to stock ELRS radio (villimikko README):** data replies confirmed were 30/32 at F500, 86/91 at F1000, 31/36 at 250 Hz and 30/34 at 500 Hz. In a separate 72 s run at 250 Hz, a RadioMaster Boxer confirmed 169/172.
- **S3 to real SX1280, FLRC ([zsdr](https://github.com/cyber-murmel/zsdr/blob/164626ec54802c204e0a940fd8e84a3b22674f70/apps/flrc/README.rst)):** 100/100 in all 36 coded cells, including 650 kb/s at CR 1/2, the ELRS setting.
- **S3 to real SX1280, LoRa ([zsdr](https://github.com/cyber-murmel/zsdr/blob/164626ec54802c204e0a940fd8e84a3b22674f70/doc/apps/lora-internals.md)):** 20/20 at SF5 and SF6, 812 kHz, after two fixes: two extra symbols of value 1 after the SFD, and a -53.5 kHz crystal correction. This is ordinary LoRa coding, not the long interleaver ELRS uses. The villimikko encoder covers that.
- **C5 as ELRS transmitter ([bench log](https://github.com/a2chub/elrs-sdr-tx-esp32c5/blob/65286c619c1efa6b2a251c16d9a66c7f63be3550/docs/en/hardware-bench-log.md)):** a BetaFPV Air65 II (SX1280, ELRS 4.1) locked with LQ 76 to 97. Its flight controller followed the sticks, at the lowest power step.

## Why F500 first

Airtimes are from `ExpressLRS_AirRateRFperf` in `upstream/ExpressLRS/src/src/common.cpp`.

| Mode | Slot | Airtime | 40 MS/s buffers | S3 transmit method |
|---|---:|---:|---:|---|
| **F500** | 2000 us | 389 us | **1** | One shot |
| F1000 | 1000 us | 389 us | 1 | One shot, half the time per slot |
| 500 Hz LoRa | 2000 us | 1507 us | 3.7 | 39.4 us symbols, hardest deadline |
| 250 Hz LoRa | 4000 us | 3300 us | 8.1 | 78.8 us symbols |

- [`wave_flrc()`](https://github.com/villimikko/esp32-s3-elrs-receiver/blob/f4dd4d6b012d3644190cdb3b394516d156373984/firmware/main/elrs/elrs_wave.h#L61) shortens the preamble to 25 bits. The packet is then 266 bits, 409 us, 16369 samples, which fits one bank. Stock hardware accepted it.
- Rough F500 budget: 0.5 ms synthesis + 0.1 ms hop + 0.41 ms on air, about 1.0 of 2.0 ms even on one core **[inference from the author's figures]**.
- LoRa in this code sends one shortened chirp per symbol from one bank: 1632 of 3151 samples by default at 250 Hz, or 2600 with `TXLONG 1`. That works but costs sensitivity. If it limits the link, move to two-bank or gapless playback.

## Blockers and risks, in order

1. **FLRC CRC seed (certain, small fix).** The villimikko code [learns the CRC key](https://github.com/villimikko/esp32-s3-elrs-receiver/blob/f4dd4d6b012d3644190cdb3b394516d156373984/firmware/main/targets/esp32/slow_reply.h#L13) and carrier offset from received packets. A transmitter speaks first and cannot. Compute it as the C5 project does: start at `0xFF0000 | OtaCrcInitializer`, then cover the sync word and payload ([code](https://github.com/a2chub/elrs-sdr-tx-esp32c5/blob/65286c619c1efa6b2a251c16d9a66c7f63be3550/firmware/main/core/flrc_codec.c#L105)). Also apply the SX1280 sync-word erratum swap that ExpressLRS applies.
2. **Carrier accuracy (certain, per board).** zsdr's DevKitC was 53.5 kHz off at 2475 MHz, about 22 ppm. There is no received packet to copy the offset from, so store a per-board correction. Measure it with an SDR, or from a stock ELRS transmitter using the receive code.
3. **ExpressLRS toolchain (untested, largest integration risk).** ExpressLRS pins `espressif32@6.12.0` with Arduino. The working S3 projects use ESP-IDF 5.4, 6.1 or 6.2. This code calls private PHY functions, some through fixed `g_phyFuns` offsets, so another PHY library may fail to link or misbehave silently. Prove the radio standalone first.
4. **Heat and duty cycle (untested for this use).** The author saw 104.9 C on the board surface and advises a heatsink, and that was mostly receiving with occasional replies. With shortened chirps, estimated sample playback occupies about 20 % of the time at F500 and 43 to 68 % at 250 Hz LoRa **[calculated]**. Limit early runs and log chip temperature.
5. **Real-time ownership.** ExpressLRS calls `Radio.TXnb()` from its timer path. The native code busy-waits and masks interrupts during playback. Pin the radio to one core and only hand packets to it. Wi-Fi, BLE and ESP-NOW cannot share the radio. Do not write flash during a link.
6. **Memory.** Playback needs fixed 64 KiB banks: 128 KiB for the villimikko single-shot layout plus its chirp table in a third bank. Reserve them from the heap and keep the linker asserts. A full ExpressLRS build may not fit **[inference]**.
7. **RF quality is uncharacterised.** Nobody has published calibrated power, harmonics or a compliance result for these modes. Output clips above roughly 250/511 on one board. The villimikko setting is amplitude 32 with 20 dB backoff. Keep it.

## Build order and pass criteria

Use a shielded box or a conducted setup with attenuation selected for measured output power and receiver limits. Remove propellers. Transmit must be off at boot, with a hard gain limit and a time limit.

| Step | Work | Pass when |
|---|---|---|
| 0 | Host tests: compare F500 bits with the C5 encoder and the ExpressLRS CRC, hop table and sync packet | Bit-exact for several binding phrases, both UID parities |
| 1 | `esp32-iq-tx` tone on the target board | Tone at the commanded offset on an SDR. Record frequency error and temperature |
| 2 | One F500 packet on a fixed channel | A stock SX1280 or SDR decoder reports a valid CRC |
| 3 | F500 scheduler: hopping, sync, sticks centred, throttle low, disarmed, telemetry off | A stock ELRS receiver with the same phrase locks. Record LQ over 10 minutes |
| 4 | CRSF input and failsafe: stop transmitting when input is lost | Receiver enters failsafe as expected |
| 5 | 250 Hz LoRa | Same as step 3, compare LQ and temperature |
| 6 | Telemetry receive | Link statistics arrive and uplink LQ does not drop |
| 7 | `RadioDriver` port into the existing `Unified_ESP32S3_2400_TX` target | Steps 3 to 6 repeat with ExpressLRS scheduling |

The receiver must run the matching ELRS major version, because the version is part of the CRC seed. The C5 transmitter and villimikko receiver target 4.x. ChiplessLRS supplies the separate 3.x fixture.

## Proposed test equipment

- **Board:** a dual-core ESP32-S3 at 240 MHz. The villimikko build refuses PSRAM (`CONFIG_SPIRAM`), so disable it.
- **Receiver:** a stock 2.4 GHz SX1280 receiver on ELRS 4.x.
- **Bench gear:** an attenuated RF path. An SDR is strongly advised for steps 1 and 2, since a receiver only reports success or silence.

## Licensing

See [third-party credits and licenses](../THIRD_PARTY.md) for the components actually used. This survey also looked at projects outside the dependency tree. Their code is excluded from the build unless explicitly listed there.

## Not verified

- Continuous S3 transmission of ELRS packets, on any mode.
- Whether the private PHY calls link under the ExpressLRS toolchain.
- Behaviour across S3 board types and chip revisions.
- Completeness: this search covered GitHub and the web on one day, and new projects are appearing daily.

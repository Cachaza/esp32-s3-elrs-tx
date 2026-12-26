# Controlled bench record · 2026-12-26

Two ESP32-S3 N16R8 development boards, revision 0.2, with internal radios only. The operator confirmed an isolated, actuator-free setup. The isolation method, coupling loss and antenna geometry were not measured. One board was controlled over its serial bridge and the other through native USB. The public UID suffix was 12345679. No stock receiver, actual handset signal or external RF measurement instrument was available.

## Final firmware

This section records the original demo. See the [subsequent validation](validation.md) for all 60 repeat trials, including the failed snapshots and gain-dependent telemetry. The original two runs gave 78/80 replies. A later four-run sweep at that same receive index gave 79/160. The new timing traces cover only CRC-accepted packets while the receiver tracker considered itself locked. Post-acquisition counts and gaps start at the first mapped packet. They omit the initial search.

Each run generated 768 synthetic CRSF records at 200 Hz, including deliberately high CH3 and CH5. The onboard UART loopback fed the same parser as live input. The second board reported CH1 at 988 → 2012 → 988 µs, CH3 at 988 µs, CH5 at 1000 µs and armed=0 at all three sample times in both runs. These are decoded channel units. Servo outputs were disabled.

| Observed | [First run](evidence/fixture3.log) | [Repeat](evidence/fixture4.log) |
|---|---:|---:|
| Uplink packets sent | 900 | 900 |
| Valid at receiver, including acquisition interval | 835 (92.8%) | 827 (91.9%) |
| RC / sync among valid packets | 833 / 2 | 825 / 2 |
| Scheduled telemetry windows | 60 | 60 |
| Receiver reply attempts / reported TX errors | 40 / 2 | 40 / 0 |
| Replies decoded at TX | 38 | 40 |
| Link statistics / other packets | 31 / 7 | 33 / 7 |
| Complete battery messages / receiver ACK increments | 2 / 6 | 2 / 6 |
| Playback bank fills / missed refill deadlines | 8100 / 0 | 8100 / 0 |
| Longest fill / callback budget | 173.1 / 338.8 µs | 173.1 / 338.8 µs |
| Minimum lead at stream call | 78.0 µs | 199.4 µs |
| Command duration including preparation and reporting | 4.188 s | 4.147 s |

The two runs yield 1662/1800 valid uplinks (92.3%) and 78/80 replies decoded per attempted reply (97.5%). There were 120 scheduled receive windows including acquisition. Receiver totals are differences between the two TXN? records in each log. The difference between successful uplinks and scheduled packets includes acquisition and receiver-side processing. It cannot be attributed entirely to RF loss. The reported link-quality field is a rolling receiver estimate. It is not the batch success fraction.

The returned C8 0A 08 00 54 00 00 00 00 00 4D EE is a synthetic 8.4 V, 77% battery message with CRSF CRC8. The ACK counter advanced as the receiver sent fragments. The receiver ended both runs with TXOFF, TXDEMO 0 and on=0. Its internal sensor reported 52 °C before each run and 50–51 °C after. No transmitter temperature or sustained thermal margin was measured. On first radio initialization NoModem calls esp_timer_init again. IDF logs an already-initialized error and the [driver](https://github.com/jonathanmuller/NoModem/blob/9d2c0de44b8a285ef93622aacff0a7deec94aa25/components/common/esp_sdr/src/esp_sdr.c#L179-L181) explicitly accepts that return.

At 240 MHz a 14793-sample stride is 88758 cycles. The callback reserves 31 µs for rearming, interrupt masking and return, leaving 81318 cycles. The dry test reserves a further 66260 + 11374 cycles for radio setup and close from [fixture2](evidence/fixture2.log), plus 10 µs arming lead in the interpacket gap. The first final run recorded a slightly longer close of 11501 cycles and a shorter setup of 64600. Their combined maxima stayed below the reserve. These are observed budgets on this build. The radio checks actual deadlines separately and aborts on a late stream.

## Final 3.x cross-check

The [final 3.x run](evidence/bench3.log) completed 960 transmissions with no scheduling misses. The ChiplessLRS fixture locked on the third sync (hop index 160, slot 641, 2.56 s into the schedule). It recorded 147 alternating slots from 668 through 960, all without reported corrections, with 7999–8001 µs between decodes. Late acquisition left only the last low-CH1 segment in this capture. The [offline replay](../tests/capture.c) reconstructs the scheduled packet for each nonce and hop index. All 147 final and 468 earlier captured payloads matched all eight bytes, including CRC. The two acquisition times differ substantially. No steady-state loss estimate follows from these short runs.

The native USB board was then flashed back to the 4.x fixture. Flash verification passed, TX returned idle with stale input and RX confirmed replies and demo disabled. Reset brings the receiver back into listening mode.

## Development evidence

- [Digital tests](evidence/test.log) decoded 1920/1920 clean 3.x packets with the ChiplessLRS blind decoder, including sample quantization and bank gaps. For each of three artificial noise levels (10, 20, 40 ADC counts RMS) all 480 cases across both UID parities passed with simulated offsets uniformly drawn within ±40 kHz. This simplified stress sweep omits multipath, analog filtering and real oscillator drift. The 4.x check compared 1920 packets and all 43 waveform segment choices with external encoders, adapting the C5 reference rate and switch scaling to the official LoRa format. Both checks use two full hop sequences.
- [Board dry tests](evidence/boardtest3.log) matched nine host waveform hashes, rejected damaged CRSF, refused invalid commands and completed both 960-slot schedules. With no valid input it sent zero frames. When the fixture stopped after 256 records, the scheduler stopped after 323 dry frames with ENODATA. Input age is measured at parsing time. This does not measure receiver failsafe latency.
- [Before the GPIO fix](evidence/before-pad.log), UART2 received zero inverted bytes. ESP-IDF resets the peripheral route when enabling GPIO output. Setting the idle level and direction before routing UART1, while retaining input sensing, gave matching 12-byte replies in 349 µs inverted and 355 µs normal. Output enable was clear on return. No handset was connected.
- [Initial 3.x failure](evidence/bench1.log) stopped before the first full packet with ETIME. [Successful 3.x run](evidence/bench2.log) completed 960 packets and logged 468 valid decodes across 235 hop indices. The logger took roughly 5 ms to capture and 2.3 ms to process. It sampled alternating slots from slot 21 through 959, with two gaps. Of 467 intervals, 465 were 7999–8002 µs and two were 16000–16001 µs. Only two decodes reported corrections. These timestamps cannot establish one-way latency or packet error rate.
- [4.x uplink only](evidence/v4-1.log) validated 881/960 packets. [Initial telemetry](evidence/tlm1.log) spent 380967 cycles filtering and missed the following transmission. [Short filter](evidence/tlm2.log) completed the schedule but decoded no replies. [Fixed receive gain 63 and longer RX reply chirps](evidence/tlm3.log) yielded 38/39 attempts. Both settings changed together, so their individual contributions are unknown.
- [First UART fixture](evidence/fixture1.log) produced 750/900 valid uplinks and 40/40 stats replies. [First demo sensor run](evidence/fixture2.log) produced 843/900 and 37/40, with two reassembled messages. These earlier runs used development revisions. Only fixture3 and fixture4 represent the final RF image. The earlier 3.x capture predates the final handset changes.

Run `scripts/replay.sh` to validate the saved logs. [Checksums](evidence/local-build.sha256) identify the local flash images. Timestamps and tool metadata can change rebuild hashes. For the v0.1.0 source release, a separate clean export fetched the pinned build sources, reused cached tool downloads, passed the host tests and log replay, and built and packaged both bridge variants and both receiver fixtures. The RF logs describe the original flashed binaries. The release rebuild was not reflashed.

## Remaining tests

Prioritize a stock 2.4 GHz SX1280 receiver with matching firmware major, test UID, model match disabled and no actuators. Verify every channel and switch, cold acquisition, dropouts, reacquisition and return traffic against a reference module. Measure timing from handset frame to receiver CRSF output with a common clock. Compare both modules under the same conducted attenuation sweep. Measure carrier offset by channel, occupied bandwidth, output power, harmonics, bank-transition emissions, turn-around, current and temperature with calibrated equipment before considering longer runs. A 3328 µs waveform in a 4000 µs slot occupies 83.2% of uplink slot time, or 78% of all slots at 1:16 telemetry. This excludes RF switching and carrier leakage. Keep the one-cycle limit until sustained behavior is characterized.

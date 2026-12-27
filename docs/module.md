# Standalone 4.x transmitter on the bench

The module build runs on the S3 without a computer sending commands or heartbeats. It takes inverted 400 kbaud CRSF on GPIO17, generates 250 Hz Wide packets, and listens for telemetry every 16th slot. The default wire direction is input only. CH3 and CH5 stay low. Keep the RF path isolated and disconnect actuators. The [incorrect control packet](incident.md) is still under investigation.

## What was measured

I used two N16R8 boards. The TX generated CRSF at 5 ms intervals over internal UART loopback. A separate generator task stops supplying frames. The transmitter runs until its input expires. No handset, Pico or stock receiver was connected.

- [RF disabled](evidence/module/dry.log). The first stream supplied 6,400 frames over 32 s. The scheduler crossed the 3,840-slot boundary twice with zero deadline misses. It stopped 16.587 ms after the last valid parse. A new stream started without a reset. After 256 good frames the generator switched to bad CRCs. The scheduler stopped at 16.585 ms. In a separate input-only boot without a cable, the board stayed idle and locked when I sent a stop byte.
- [Isolated RF](evidence/module/rf.log). The receiver was the guarded S3 endurance build. All 3,511 recorded uplinks matched the reconstructed input bytes. Eight of 3,508 RC updates and one of 12 sync packets were missing. The TX decoded 231 of 234 telemetry windows and reassembled 12 CRSF messages. Both rates fell below the 99.9% soak target. The shortest measured TX launch lead was 12,603 cycles (52.5 µs at 240 MHz). No TX deadline misses were reported. The shortest periodic yield took 812 µs. That measures elapsed time across the yield, not CPU utilization.
- After the input stopped, the TX stopped scheduling at 17.690 ms from the last valid parse. The RX reported software link loss 505 ms after its last update. These are separate counters. The receiver attempted 235 replies while the transmitter listened 234 times. The independent receiver can continue after input cutoff. I didn't pair attempts to individual listening windows.
- Slot 2,908 carried `54000004c0bf6bcd` at both ends. The check build keeps that input word plus the actual CH1 endpoint and ACK choices for each packet and a rolling checksum over every byte passed to the waveform generator. The verifier regenerates the remaining fields, checks the checksum, and compares each RX payload in slot order. This can detect contradictions in the fixed stream. It doesn't record the transmitted analog waveform or explain the original failure.

The test images share the module scheduler and use a separate stimulus. The RF source lasts 15.36 s including setup, with an independent 3,840-slot ceiling so the receiver's nonce and hop pair uniquely identifies each uplink. This test ended at slot 3,754. RF across a wrap, reconnection on air, operation over longer intervals, and the real SPORT interface remain untested on this build. The [previous longer runs](rc-loss.md) used the supervised firmware.

## Standalone builds

Follow the [setup guide](bench.md) first. Use a public test UID for loopback. For a private build, supply an eight-digit lowercase UID suffix or use `--phrase` to read a binding phrase at a hidden prompt. The helper uses the pinned ExpressLRS configurator's UID convention. The derived suffix is in the build cache and firmware. Keep private builds out of public archives.

```sh
scripts/build.sh module-dry 12345679
scripts/build.sh module-rf --phrase
```

Flash the selected directory using the [bench guide](bench.md). Start with `build-module-dry` and [verify the handset wiring](handset.md) before connecting anything. The dry build computes the waveform without linking the radio. **The live RF build starts transmitting automatically when it sees valid input.** An EN or RTS hardware reset can re-enable it. The optional third argument `--return` on `module-rf` enables single-wire telemetry replies. Leave it off until electrical levels and bus release have been verified. This is a fixed build configuration. There is no on-air binding wizard.

1. The module waits for valid RC frames spanning at least 16 ms. A gap over 16 ms starts a new stream. This reuses the existing one-hop freshness threshold. At a 5 ms cadence the usual start requires five frames. Times are parser timestamps, not electrical edge timestamps.
2. Setup initializes the radio and clears the previous session's telemetry state. Every 4 ms slot rechecks freshness and stream identity. Stale or replaced input ends the session. A new valid stream can restart it. Losing receiver telemetry alone does not stop the uplink. Normal sync continues every 1.28 s for reacquisition.
3. At the 3,840-slot boundary only the slot index repeats. The nonce, frequency index and reply cadence all repeat together here. The module yields to the idle watchdog every 960 slots and samples temperature after capture. The RF build uses the same 60 °C trip as the supervised bench firmware.
4. Any console byte requests a stop. During a stream it is checked every 16 slots (64 ms) and after setup. Cancellation, thermal, encoding and scheduling failures lock the module until a hardware reset. A non-power-on reset reason also locks the RF image. Disconnect the input before reset. Receiver hardware and flight controller failsafes have not been tested.

## Reproduce

Replay the saved measurements without opening any serial ports. The RF command returns **2** on this archive because delivery missed the target. An integrity failure is a separate error.

```sh
python3 tests/check_module.py
python3 scripts/module_check.py docs/evidence/module/dry.log
python3 scripts/module_check.py docs/evidence/module/rf.log
```

For new bench tests, disconnect GPIO17 and use a new log path each time. The check images use the public UID, require an explicit trigger per boot and never drive handset replies. The runner resets the TX with RTS and compares its ELF identity before sending the trigger. Use the same USB bridge and [port selection procedure](bench.md) as the previous tests.

```sh
scripts/build.sh module-check-dry
(cd build-module-check-dry && ../.venv/bin/esptool --chip esp32s3 -p "$TX" -b 230400 write-flash @flash_args)
.venv/bin/python scripts/module_check.py .local/check-dry.log --tx "$TX"

scripts/build.sh module-check-rf
scripts/build_rx4.sh --endurance 12345679
(cd build-rx4-endurance && ../.venv/bin/esptool --chip esp32s3 -p "$RX" -b 460800 write-flash @flash_args)
(cd build-module-check-rf && ../.venv/bin/esptool --chip esp32s3 -p "$TX" -b 230400 write-flash @flash_args)
.venv/bin/python scripts/module_check.py .local/check-rf.log --tx "$TX" --rx "$RX" --shielded-no-actuators
```

For an independent source, [pico_crsf.py](../scripts/pico_crsf.py) targets [MicroPython UART](https://docs.micropython.org/en/latest/library/machine.UART.html) on the [RP2040](https://docs.micropython.org/en/latest/rp2/quickref.html). Use only the input-only `module-dry` firmware with the handset disconnected. With both boards off, connect Pico GP0 to S3 GPIO17 and GND to GND. Power each over USB. Run the file manually on the Pico. It sends endpoint changes, silence, a second stream and bad CRCs. I checked the frame bytes against the actual C parser. Pico timing and pin behavior have not been measured.

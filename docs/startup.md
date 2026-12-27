# Earlier channel updates on the S3 receiver

[Bench setup](bench.md#instrumented-validation) · [Raw captures](evidence/startup/pairs/) · [Firmware hashes](evidence/startup/firmware.sha256) · [Host tests](evidence/startup/upstream.log)

The S3 receiver can follow the hops and decode RC packets while it waits for a matching sync before updating its channels. The normal transmitter sends a sync at slots 1, 321 and 641. The experimental mode adds ten chances to match during the first 1.28 seconds. All ordinary commands keep their previous schedule.

## Results on December 26, 2026

**Keep the normal schedule as the default.** The extra syncs made controls available sooner in 11 of 14 adjacent pairs. They helped when the tracker was already following the hops before the last extra sync at 1.168 s. Three early runs still missed the first freshness check. This sample does not establish a reliability improvement.

| Measurement | Normal | Early |
|---|---:|---:|
| Bursts completed without a TX refill miss | 14/14 | 14/14 |
| First tracked slot, median | 656 ms | 502 ms |
| First channel update, median | 1,288 ms | 601 ms |
| First channel update, range | 1,288–2,568 ms | 281–2,582 ms |
| Median time from first tracked slot to first update | 632 ms | 99 ms |
| All three channel samples fresh and correct | 13/14 | 11/14 |
| Mapped uplinks including acquisition | 10,490/12,600 | 9,640/12,600 |
| Channel updates / RC slots after match | 8,054/8,073 | 9,192/9,229 |
| Parser to decode after match, median / p95 | 7.56 / 10.83 ms | 7.60 / 10.87 ms |
| Downlinks decoded / attempts / scheduled windows | 527/540/840 | 619/621/840 |
| Complete synthetic battery messages | 27 | 36 |

The median paired reduction was 687 ms. The two sets had different initial tracking times. [014](evidence/startup/pairs/014.log), [021](evidence/startup/pairs/021.log) and [026](evidence/startup/pairs/026.log) in early mode and [020](evidence/startup/pairs/020.log) in normal mode all started tracking too late for the additional syncs. They remain in the totals. In 021 the matching sync itself gave lock and was absent from the tracked packets. The RX sync timestamp placed it at 2.56 s, before the first logged packet at 2.576 s. All 294 logged RC updates were retained.

The additional opportunities changed startup time, with little difference in median latency after matching. Earlier matching also creates more chances for replies. The first run alone accounted for ten of the thirteen missing normal-mode replies and all nine RX transmit errors. This comparison cannot attribute the reply difference to the new schedule.

### Where a latency spike came from

[Run 027](evidence/startup/pairs/027.log) captured a periodic receiver recalibration lasting **18,103 µs**. It occurred between the frame delimiter and decoder completion for slot 335. The receiver had sent a telemetry reply and deferred processing that uplink. The calibration spanned parts of scheduled slots 336–341. Slot 336 was reserved for telemetry. The next five uplinks were missing and reception resumed at slot 342. The estimated parser-to-decode delay reached 29.20 ms. This is one directly observed event in normal mode. Earlier spikes lack matching instrumentation.

Moving recalibration into a verified idle period is worth testing on the fixture. A continuous link may have no such period, so simply skipping calibration could mask a drift problem.

## What changes

The profile-only command `SHIELDED ACQUIRE 4 12345679` uses the public UART fixture. Like `SHIELDED FIXTURE`, it holds CH3 and CH5 low. There are still 900 uplinks and 60 listening slots in 3.84 seconds. Ten RC packets become syncs at slots 5, 37, 69, 101, 133, 165, 197, 229, 261 and 293. Each is the second slot on a hop, where the upstream TX also permits an immediate sync. Spacing them two telemetry periods apart limits the cost to ten of 897 RC slots. Offset 5 puts them away from reply turnaround and the existing syncs.

All ten replace CH11 in the Wide auxiliary rotation. Its longest scheduled interval rises from 36 to 64 ms during startup. No auxiliary exceeds 64 ms and the four main channels still have a maximum scheduled gap of 12 ms. These are schedule properties before losses. This is one reason the experiment stays opt-in.

With this UID, the extra syncs are on channels 15, 17, 25, 54, 9, 18, 56, 65, 70 and 72. None lies in the fixture's [initial search window](https://github.com/villimikko/esp32-s3-elrs-receiver/blob/f4dd4d6b012d3644190cdb3b394516d156373984/firmware/main/targets/esp32/elrs_cmd.h) around 2440 MHz. A disconnected [stock RX](https://github.com/ExpressLRS/ExpressLRS/blob/ae3e588bd24490777c651413b37b9572468883c5/src/src/rx_main.cpp#L324) initializes on the normal sync frequency. This test targets the wait **after** hop tracking begins. It cannot establish faster stock discovery.

## How to read the measurements

Both boards ran the same respective images throughout. Each run reset the S3 tracker at 250 Hz with the same UID and telemetry ratio. The TX telemetry receive index was 32, transmit gain stayed at its minimum, and the bench remained isolated and actuator-free. The boards stayed powered. The order was normal, early, early, normal seven times. Adjacent runs form 14 pairs with alternating order. At about 11 seconds per run, 28 is the first multiple of four expected to cross the receiver's five-minute periodic recalibration interval. This is an exploratory sample on one board pair.

- **First tracked packet** uses the first logged packet's scheduled slot. Earlier acquisition packets are outside the trace.
- **First application update** comes from the actual increment of the receiver's channel update counter, after `out_values()`. The final `TRACE INFO` reports a one-based record number, local completion time and the associated sync's frame delimiter time. A sync that first gave lock can precede the stored records. It never counts as an extra logged packet.
- **Time origin** is the first scheduled transmission. Add the first update's slot offset, the nominal 1,260.31 µs to the frame delimiter and the receiver's local elapsed time from that delimiter to the channel update. This estimate excludes command setup, the handset and physical outputs. Timing within a burst still depends on the receiver estimator. The first update can precede the arrival of all auxiliary channels.
- **Reply counts** change with match time because the RX starts replying earlier. Compare successes per attempt as well as scheduled windows. The two modes place different workloads on the receiver.
- **Periodic recalibration** is timed only around the call in the receiver's `combo_turnaround()`. A zero duration does not rule out other calibration paths. The trace also reports spacing between successful RC decoder completions. A delayed decode can result in a long gap followed by a short one.

## Reproduce

For offline replay use `scripts/replay.sh`. With both profile and trace builds flashed, use the [same bench precautions and port variables](bench.md#instrumented-validation). Leave GPIO17 disconnected. The scripts require a fresh output directory and stop on timing faults, failed shutdown checks or the same thermal guard used in the earlier trials.

```sh
shasum -a 256 build-profile/s3link.{bin,elf} build-rx4-trace/esp_sdr.{bin,elf} > .local/startup.sha256
.venv/bin/python scripts/series.py --tx "$TX" --rx "$RX" --shielded-no-actuators \
  --stop-c 60 --out .local/pairs --compare-startup --gains $(python3 -c 'print("32 "*28)')
python3 scripts/startup_report.py --manifest .local/startup.sha256 .local/pairs
python3 scripts/analyze.py --manifest .local/startup.sha256 .local/pairs/*.log
```

The [upstream harness](upstream.md) requested the extra syncs using the real immediate-sync path. It matched 522,240 transmitted packets across 256 UIDs. It checked alignment after joining at slot 1 and separately placed the simulated RX on each extra hop. All 2,560 pre-tuned syncs passed. This exercises packet handling and explicitly bypasses scanning. The normal upstream scheduler does not request this pattern. The mutation test rejected all 22 altered implementations.

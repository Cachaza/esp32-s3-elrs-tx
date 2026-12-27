# How soon does the receiver update the controls?

[Captured bursts](evidence/acquisition/) · [Offline comparison](../scripts/acquisition_report.py) · [Earlier startup test](startup.md) · [Bench setup](bench.md#instrumented-validation)

**The receiver caught the opening sync in 12 of 12 paired trials.** It applied the first control update in 18.16 to 18.30 ms using the normal TX schedule. [Jump to the measurements](#paired-results) or [repeat the experiment](#reproduction).

The receiver can detect packet timing, track the frequency hops and still have no controls. It needs a matching sync and a subsequent RC packet before it applies channels. In [one earlier run](evidence/maintenance/runs/019.log), it tracked 199 packets after the last sync and never applied a single update.

I measured the first channel update from the first scheduled uplink. The target was **1.30 seconds**. The first regular sync after startup begins at 1.28 s and the earlier successful updates clustered around 1.288 s. The extra 20 ms allows five packet intervals for the first update. This is a bench comparison target. It excludes radio setup, physical stick sampling, flight controller processing and servo output.

## What happens during acquisition

The [pinned S3 receiver](https://github.com/villimikko/esp32-s3-elrs-receiver/blob/f4dd4d6b012d3644190cdb3b394516d156373984/firmware/main/targets/esp32/elrs_cmd.h) searches 15 channels around 2440 MHz. A blind capture looks for the start-of-frame delimiter. It only uses the timing. A later timed capture must provide the payload. This makes slot 1 a poor opportunity to join from silence. Regular sync packets in this fixture start at 0, 1.28 and 2.56 s.

The default receiver drops this initial timing after more than eight consecutive failed attempts. It counts captures where the transmitter has hopped outside the search band. The public UID has a maximum separation of 20 hops between searchable hop starts. At four slots per hop, that gives an experimental limit of 80. A capture attempt can skip slots, so this is not a wall-clock timeout. Keeping a false timing estimate longer could delay recovery. The existing locked-link timeout, CRC, UID and model checks stay in place.

Changing just the last byte of the public UID gave maximum separations of 56 to 168 slots, with 124 of 256 sequences above 80. This calculation uses channel spacing alone. It does not simulate the RF decoder or predict a success rate.

## Initial transmitter experiment

I added sync packets on the third slot of a hop inside the search band. There is at least one preceding uplink for the timing detector. Regular sync hops and all telemetry windows retain their original assignments. For this UID, the first version replaced 42 of the 897 RC packets.

In [six pairs](evidence/acquisition/band/) the extra syncs gave earlier controls in five pairs. The median fell from 2,568 to 1,056 ms, and the number of runs within 1.30 s rose from two to four. But the receiver only attempted 214 replies in 271 windows after matching, compared with 159 of 160 in the normal group.

The receiver checks for a newer RC packet before replying. At 250 Hz it can make this decision before processing slot 15 of each 16-slot period. A sync at slot 14 can therefore suppress the reply at slot 16. The traces show 54 such syncs after or at first match and 57 skipped windows. These are aggregate counts. Individual skip reasons were not logged.

The revised schedule leaves slot 14 for RC, removing 12 of the 42 extra syncs. Scheduled gaps remain at most 12 ms for primary controls and 64 ms per Wide auxiliary, before packet loss. Across the same 256 suffixes, the revised schedule adds 24 to 38 syncs. Only the exact public fixture command in the profile TX can select this schedule.

## Timing retention with the normal transmitter

I ran [12 pairs](evidence/acquisition/phase/) with the receiver powered throughout. Both sides of each pair used the normal sync schedule. I changed only the receiver's unlocked miss limit with its existing `TXACQ` command.

| Unlocked limit | First tracked packet, median | First update, median / worst | By 1.30 s | Delimiter hits / search resets |
| --- | ---: | ---: | ---: | ---: |
| 8 | 684 ms | 1,288 / 2,569 ms | 8/12 | 27 / 15 |
| 80 | 300 ms | 1,288 / 1,289 ms | 12/12 | 12 / 0 |

Four pairs gained about one full sync interval. The other eight differed by less than a millisecond. Holding timing helped the receiver be ready for the next sync. It did little for the median because the transmitter still sent that sync at 1.28 s. The receiver applied 5,932 of 5,980 post-match control packets at 8 and 7,133 of 7,176 at 80. The transmitter decoded 388 of 400 and 466 of 480 attempted replies respectively. Each arm had 720 scheduled telemetry windows including the wait for sync.

## Moving the extra syncs away from reply planning

At a limit of 80, the revised schedule gave [earlier controls in five of six pairs](evidence/acquisition/combined/). The median fell from 1,288 to 429 ms. In [run 005](evidence/acquisition/combined/005.log), tracking began at 2,220 ms, the first matching sync arrived at 2,340 ms and controls updated at 2,349 ms. The first sampled channel was stale. The receiver recorded one delimiter hit and no search reset. These counters cannot tell us when it first detected timing or why tracking took that long.

| Miss limit | TX schedule | By 1.30 s | Ever updated | Replies decoded / attempted / windows after match |
| --- | --- | ---: | ---: | ---: |
| 80 | Normal | 6/6 | 6/6 | 227 / 237 / 240 |
| 80 | Revised | 5/6 | 6/6 | 279 / 289 / 290 |
| 8 | Normal | 4/6 | 6/6 | 193 / 199 / 200 |
| 8 | Revised | 4/6 | 5/6 | 235 / 241 / 244 |

Each row covers 360 scheduled reply windows. The last column excludes windows lost before matching. The two comparisons ran separately. Only compare schedules within a given limit.

At the default limit, [run 010](evidence/acquisition/revised/010.log) never delivered a packet. It recorded four delimiter hits and four resets. The update counter stayed at 53,568 and the lost flag stayed set in all five samples. The previous channels were still readable. The test checks freshness separately for exactly this reason. [Run 002](evidence/acquisition/revised/002.log) passed the channel checks but missed the 1.30 s target at 1,338 ms.

## Repeat from reset

I repeated the normal TX comparison with a [fresh RX reset before every run](evidence/acquisition/reset/). Both arms loaded the missing tuning values. At 8, six of six updated by the deadline, with two search resets. At 80, five of six did, with zero search resets. [Run 010](evidence/acquisition/reset/010.log) began tracking at 2,092 ms and applied controls at 2,568 ms. This did not reproduce the earlier advantage. The samples are small, on the same board pair and one hop sequence. I kept the original default.

## Choosing the first hop to try

[Control 004](evidence/acquisition/revised/004.log) reported four packets at hop 45 with nonces 124 to 127. The next valid timestamps place them in slots 380 to 383 at hop 95. Their CRCs and payloads fit those slots. The strict analyzer rejects the run. Replay recognizes this exact file by SHA-256, verifies those packets separately and excludes them from tracking. No control updates occurred until after the sync at 2.56 s.

Each frequency appears three times per sequence. At 250 Hz the fixture advances the hop index every four slots. The 8-bit nonce wraps every 64 hops and the sequence wraps every 240. Both periods are multiples of 16. For this aligned transmitter, the reference hop and the reference nonce divided by four must therefore agree modulo 16. The [optional ordering helper](../scripts/probe_order.h) moves a unique match to the front. It leaves ties alone, preserves every fallback and never treats the guess as proof of lock.

The [host test](../tests/probe_order.c) covers 256 UID suffixes and the complete 3,840-slot joint period. For each searchable uplink it supplies the exact frequency, with all three candidates still available. It chose the true hop first in 151,764 of 171,108 cases, compared with 57,044 in index order. Those are ideal frequency observations. Real captures can miss the signal, resolve a unique candidate already or pick the wrong frequency. A transmitter with different initial counter alignment may violate this assumption.

[All twelve ordering runs](evidence/acquisition/priority/) updated by 1.30 s with normal TX and limit 80. The move counter was **zero** in every run. Before hop 80, the true candidate is already first in index order for an exact channel observation. This is a regression check only. A useful comparison must start listening later in the sequence. Run 000 was the first preparation after flashing. Later runs reused the powered RX.

## Listening for the opening sync

The experimental receiver tunes to the normal 2440.4 MHz sync channel. Setting the local oscillator 4 MHz below it puts the signal one quarter of the sample rate from DC. [Neon's preamble detector](../scripts/rx_acquire.py) looks for an upchirp in 208 µs of IQ. On a hit, the receiver captures 6,000 filtered samples (3.69 ms) through the pinned receiver's streaming decoder. The normal transmitter still sends 897 RC packets and three sync packets in each burst.

Only a full sync packet can give the new path a lock. A timing hit or RC packet alone cannot. A lock still needs the normal matching and model checks before controls or telemetry. The decoder uses a separate 7,168-byte FFT workspace (seven arrays of 512 16-bit words) so it can leave the telemetry waveform in place. Both capture buffers must return before resuming the ordinary receiver. Search stops on lock, shutdown or after 3.2 s from enabling replies. That allows 2.56 s to reach the last sync plus 640 ms for the observed roughly 330 ms TX setup and decoding. The ordinary receiver takes over if the search times out.

The [quiet run](evidence/acquisition/quiet.log) recorded 7,673 probes with zero triggers and zero updates during 3.84 s without a transmitter burst. That works out to about 417 µs per probe during the 3.2 s search. A single quiet test says little about interference. In the [pilot](evidence/acquisition/seek-pilot/000.log), the first trigger caught the opening sync. The first applied packet was slot 4, about 18.07 ms after the scheduled start. The transmitter decoded 60 of 60 replies. The pilot is separate from the paired results.

The [synthetic test](../tests/seek.c) sweeps 44 start offsets at 10 µs spacing with an assumed 430 µs probe cycle and 180 µs switching delay. It compares all eight decoded bytes with the original sync and allows 12 samples of delimiter error (about 7.4 µs). The detector uses four half-symbol offsets, requiring one peak ratio of 16 or two consistent peaks of 9 one symbol apart. These are experimental settings. They caught all 44 offsets in each of three deterministic amplitude, noise and polarity cases. There were no false triggers in 2,000 noise probes and no detections in 50 noise streams, using a fixed random seed for regression testing. The test also rejects one packet offset by a channel. It approximates the filter, omits DAC seams and does not measure receiver sensitivity.

### Paired results

Both arms in [these 24 bursts](evidence/acquisition/seek/) used the same two firmware images, standard three-sync TX schedule, unlocked limit of 8 and preloaded reply tuning values. Only the receiver search changed. The 350 ms stretch goal tests whether the receiver can update well before the second sync.

| Measurement | Ordinary search | Sync-only search |
| --- | ---: | ---: |
| Opening sync matched | 0/12 | 12/12 |
| First update by 350 ms | 0/12 | 12/12 |
| First update by 1.30 s | 9/12 | 12/12 |
| Any update in 3.84 s | 11/12 | 12/12 |
| First update, median of successes | 1,288.29 ms | 18.23 ms |
| First update, observed range of successes | 1,288.25 to 2,568.61 ms | 18.16 to 18.30 ms |
| Applied RC / scheduled RC after match | 5,957/5,980 | 10,692/10,764 |
| Replies decoded / attempted / scheduled | 399/400/720 | 712/720/720 |
| Complete demo battery messages | 20 | 36 |
| Estimated post-sync latency, median / p95 | 7.52 / 10.85 ms | 7.54 / 10.86 ms |
| Absolute delimiter spacing residual, p95 / max | 2 / 16 µs | 2 / 40 µs |

The opening sync gave the receiver more time to send telemetry. Decoding per attempt actually fell from 99.75% to 98.89%. The typical delay once linked barely changed. Latency uses the [existing timestamp model](validation.md), and the spacing residual measures the RX packet timestamps. Neither measures physical stick-to-servo delay.

There were 8,571 probes, 12 triggers and 12 full-sync locks in the new arm. Every first applied packet was slot 4, missing slots 2 and 3. Those 24 missed RC opportunities are included above. On the ordinary side, [000](evidence/acquisition/seek/000.log) and [020](evidence/acquisition/seek/020.log) started late. [007](evidence/acquisition/seek/007.log) tracked 289 packets after the last sync but never applied controls. Its lost flag remained set. The offline checks keep this trial in the denominator even though it has no latency sample.

The TX missed no scheduling deadlines in either arm. The lowest launch lead was 182.26 µs. Peak reported die temperatures were 54 °C RX and 49 °C TX. These results cover separated bursts only. The sync channel was quiet in the preceding telemetry slot. A different transmitter phase, another UID, interference or a weak signal can change the outcome.

### Reset and fallback checks

The next build rejects a pre-existing lock and waits for the worker to finish before entering search. The linker map places the end of BSS at `0x3fcaf8f0`, leaving 1,808 bytes below the reserved RF bank at `0x3fcb0000`. That is static placement margin, separate from free heap.

In the [delayed-start test](evidence/acquisition/fallback/000.log), the host waited 3.203 s after enabling the RX before it commanded the TX. The new path made 7,656 probes with no triggers or lock. Ordinary search then tracked at 220 ms, applied controls at 1,288.27 ms from TX start and enabled 40 replies, all decoded. This tests one timeout followed by a live signal.

In [four fresh-reset pairs](evidence/acquisition/seek-reset/), the new build caught the opening sync four times and updated at 18.01 to 18.19 ms. The control updated at 1,288.25 to 1,301.87 ms. One control missed the 1.30 s target even though it passed the fixture check. The new path applied 3,565 of 3,588 RC packets after match and decoded 239 of 240 replies. Ordinary search applied 2,380 of 2,392 and decoded 158 of 159 attempts in 240 scheduled windows.

Claude reviewed the receiver changes against the pinned source. I limited stream acquisition to full syncs, separated the FFT storage from telemetry and extended the search window to cover the third sync after TX preparation. The reset series also includes the worker and pre-existing lock checks. Source review and tests on the same pair of boards still leave independent hardware replication open.

## Reproduction

Run `scripts/replay.sh` for offline replay. With [pinned sources installed](bench.md), `scripts/test.sh` includes the synthetic probe test and `scripts/upstream_test.sh --self-check` exercises the protocol comparison. The [revised upstream run](evidence/acquisition/upstream.log) matched 522,240 packet encodings from 256 UIDs and accepted 8,008 additional syncs on pre-tuned simulated receivers. The test deliberately asks the upstream code to encode syncs at those positions. It does not show that a production transmitter chooses them or that a stock receiver scans those frequencies.

For new RF trials, use the [instrumented bench](bench.md#instrumented-validation), two isolated S3 boards, no actuators, GPIO17 unwired and the public test UID. The 60 °C stop is a bench precaution. Each 3.84 s burst has 900 uplinks and 60 scheduled replies. The runner inserts at least one full sequence of silence between bursts. Use a new directory each time.

```sh
scripts/build.sh profile
scripts/build_rx4.sh --seek
(cd build-profile && ../.venv/bin/esptool --chip esp32s3 -p "$TX" -b 230400 write-flash @flash_args)
(cd build-rx4-seek && ../.venv/bin/esptool --chip esp32s3 -p "$RX" -b 460800 write-flash @flash_args)
shasum -a 256 build-profile/s3link.{bin,elf} build-rx4-seek/esp_sdr.{bin,elf} > .local/new-seek.sha256
.venv/bin/python scripts/series.py --tx "$TX" --rx "$RX" --shielded-no-actuators \
  --stop-c 60 --out .local/new-seek --compare-seek --gains $(python3 -c 'print("32 "*24)')
python3 scripts/acquisition_report.py --manifest .local/new-seek.sha256 \
  --experiment seek .local/new-seek
```

All pairs use gain index 32, rate 27, Wide and 1:16 telemetry. Blocks run control, experiment, experiment, control to balance order. Six blocks in the main comparisons give 12 trials per mode. Three blocks in each pilot give six trials per mode. These are exploratory sample sizes on one pair of boards. The paired results cannot establish a fleet failure rate.

| Archived series | Runner option | TX source | RX source |
| --- | --- | --- | --- |
| band | `--compare-band` at `a8cb568` | `294fae3` | `b1b70a2` trace |
| phase | `--compare-phase` | `294fae3` | `b1b70a2` trace |
| combined | `--compare-combined` | `4d55c42` | `b1b70a2` trace |
| revised | `--compare-band` | `4d55c42` | `b1b70a2` trace |
| reset | `--compare-reset` | `4d55c42` | `b1b70a2` trace |
| priority | `--compare-priority` | `4d55c42` | `1b17a7c` trace |
| seek | `--compare-seek` | `4d55c42` | `366ec92` seek |
| seek-reset | `--compare-seek-reset` | `4d55c42` | `a595528` seek |

Use the current runner unless specified. Each series has its own binary and ELF hashes. The receiver and transmitter print the ELF hashes at run time. Rebuilds can have different hashes. Use a fresh manifest for them. The 42-extra-sync image and its runner predate explicit timing selection. The other prepared trials set the limit before the trace and restore 8 after the dump.

For the reset comparison use `--compare-seek-reset`, eight gains of 32 and `--experiment seek-reset`. Two four-run blocks repeat both pair orders with fresh resets, matching the [earlier reset protocol](maintenance.md#first-burst-after-a-reset). For the single fallback test, use the same search build and run the following from the project root. The host checks for a fresh receiver before waiting through the full search window.

```sh
.venv/bin/esptool --chip esp32s3 -p "$RX" run
sleep 2
.venv/bin/python scripts/bench4.py --tx "$TX" --rx "$RX" --shielded-no-actuators \
  --stop-c 60 --rx-gain 32 --maintenance --prime --fixture --trace --seek \
  --after-search --log .local/new-fallback.log
python3 scripts/analyze.py --manifest .local/new-seek.sha256 .local/new-fallback.log
```

Omit `--after-search` to reproduce the single pilot. To repeat the quiet check, leave the TX idle. With the receiver below the same stop temperature, send the commands from the [quiet log](evidence/acquisition/quiet.log) in order, waiting for each response and pausing for 3.84 s after `TXON`. Always verify `TXOFF`, demo off and `on=0` even if an earlier response fails.

The search tests exercise the public bench UID and one frequency schedule. Repeating them with an independent 250 Hz transmitter should check whether RC traffic just before a sync triggers an early capture. The fixture reserves slot 0 of each sync hop for telemetry. The measured starting phase and frequency are favorable to the detector.

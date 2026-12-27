# RC packet loss at 250 Hz

I tested capture length and timer sleep on the same pair of ESP32-S3 N16R8 boards. The TX ran the 4.x Wide UART loopback fixture. The RX ran the instrumented S3 firmware. The UID was `12345679`, the telemetry ratio was 1:16 and [earlier capture after replies](soak.md#first-rc-update-after-a-reply) was enabled throughout. Both boards were reset before each run. RX physical outputs stayed disabled.

## Repeated 245.76 s runs

Each run started from reset with the same images as the timer sleep comparison. The receiver preferred whole captures, kept timer sleep enabled and started earlier after telemetry. I disabled optional IQ copying. Each run scheduled 57,408 RC slots and 3,840 telemetry windows. At 99.9% delivery, that allows 57 RC misses and three missing replies per run.

| Measurement | [First run](evidence/rc/whole-long.log) | [Repeat](evidence/rc/whole-repeat.log) |
| --- | ---: | ---: |
| RC updates applied | 57,365 (99.9251%) | 57,357 (99.9112%) |
| Telemetry replies decoded | 3,836 (99.8958%) | 3,836 (99.8958%) |
| RC slots with no observation | 2 | 2 |
| Whole capture failed | 9 | 4 |
| Short decoder misses / submissions | 5 / 3,845 | 14 / 3,848 |
| Whole decoder misses / submissions | 27 / 53,552 | 31 / 53,554 |
| First sync to first applied RC | 16.802 ms | 16.819 ms |
| Longest nominal RC gap | 16 ms | 16 ms |
| Software link timeout after last update | 503 ms | 505 ms |

**RC passed in both runs. Telemetry fell one reply short in each.** All 7,680 reply windows had a launch attempt, with no reported launch errors. The eight failed decodes occurred at eight different slots. Neither run showed a payload mismatch or a TX scheduling miss. The [earlier CRC-valid wrong update](endurance.md#a-bad-channel-update-passed-crc) is still unexplained. These two runs use one UID, one board pair and a generated input. They don't establish compatibility with a stock receiver.

Of the 94 RC losses, 77 reached the decoder. Of the 19 missed short decodes, 17 were immediately before telemetry. The other two were both slot 17. The predicted early tuning cache refreshes each had an accepted first RC opportunity in both runs (46 per run).

In the first run, whole capture failed at slots 222 and 472, 11,722 and 11,972, and 46,221 and 46,471. Each pair is exactly one second apart at 250 Hz. The receiver's aggregate counters show three switch timeouts, two missing bank boundaries and five end timeouts. They cover a longer interval than the scheduled RC slots, so I can't assign those causes to individual failures.

Neon suggested grouping failures by slot number modulo 250. Eight of nine failed whole captures in the first run fall at phase 222 early and 221 later. In the repeat, all four fall at phase 173 early and 172 later (slots 5,673, 16,423, 50,922 and 51,172). This pattern is consistent with periodic work or interference. The logs don't identify an interrupt, a task or an RF source. A useful next measurement is the actual delay across ADC start and bank switch for each failed slot, before changing task priorities.

The [previous long run](soak.md) lost 127 RC updates and nine replies. The firmware, post-reply timing and recording length all changed between experiments. The shorter comparisons below isolate individual settings. Capture length also depends on the slot's position relative to telemetry, so the two decoder submission counts alone aren't a controlled comparison.

## Matched trials

Each row combines two 30.72 s runs, including acquisition. In each series I ran A, B, B, A to reduce the influence of a gradual change in conditions. The [comparison script](../scripts/rc_report.py) checks image hashes, UID, length, recovery setting and command order. The receiver reports how often it selected short captures and how long it slept. All four runs per series used the same binaries. Series two added per-slot instrumentation, so compare settings within a series.

| Series | Setting | RC losses per run | Total missed / scheduled | Telemetry decoded |
| --- | --- | --- | --- | --- |
| [Capture A](evidence/rc/policy0.log) | Adaptive | 12, 28 | 40 / 14,352 | 958 / 960 |
| [Capture B](evidence/rc/policy1.log) | Prefer whole | 9, 11 | 20 / 14,352 | 959 / 960 |
| [Wait A](evidence/rc/nap0.log) | Timer sleep | 6, 10 | 16 / 14,352 | 958 / 960 |
| [Wait B](evidence/rc/nap1.log) | Active wait | 13, 9 | 22 / 14,352 | 959 / 960 |

Both capture trials used the default timer sleep. Both wait trials preferred whole recordings. The strongest result in a single short run was 7,170 of 7,176 RC updates (99.9164%). That trial lost one telemetry reply out of 480. Neither pair of settings demonstrated repeatable 99.9% delivery in both directions. The spread between the adaptive runs alone was 16 misses.

The pinned firmware normally switches to shorter captures on strong signals and returns to longer ones after a miss. `--capture whole` sets the existing half_on option to zero, preserving rest mode 7 and 100 µs wake lead. This gives the decoder access to more parity symbols, changes its scheduling and usually aims 45 µs earlier. A slot before telemetry still needs a short recording to leave time to reply. A busy worker can also prevent whole capture. The half counter records planner choices, so a zero counter doesn't mean all recordings were long. The newer page counters measure actual decoder submissions. All changes are confined to the supervised fixture and the default capture policy remains adaptive.

## Where the misses happen

With the diagnostic build, the receiver records one 20-byte entry per slot in PSRAM, up to 1,228,800 bytes. Each completed page reports how many RC slots reached the decoder as short and whole recordings. After shutdown the host requests details for every missing scheduled RC slot. A missing stage means there was no instrumented locked job or explicit skip for that slot. It includes early acquisition and cannot by itself prove a cause.

| Stage | What the receiver recorded |
| --- | --- |
| 0 | No observation |
| 1, 2 | Capture skipped at the deadline, with 2 indicating a full tune |
| 3, 4 | Whole or short capture failed before decoder submission |
| 5, 6 | Short or whole buffer reached the decoder, no accepted RC update |

The optional `--loss-iq` switch saves up to eight failed RC decodes per run in a separate 256 KiB buffer. These are filtered, polarity-corrected samples after blanking. Copying can perturb the next slot, so these runs are separate from the performance comparisons. The earlier guard still takes its own independent snapshot of a contradictory CRC-valid word.

- [Adaptive](evidence/rc/miss-adapt.log) missed 17 RC slots. The first two were unobserved. The receiver saved the first eight failed decodes.
- [Whole preferred](evidence/rc/miss-whole.log) missed 12. Two were unobserved, three failed during whole capture, five reached short decoding and two reached whole decoding. The three capture failures were exactly 250 slots apart. These records lack the internal failure reason, so the one-second spacing alone doesn't establish the cause.

### Offline replay

The [replay](../scripts/replay_misses.py) corrects the recorded carrier offset and searches every whole-sample position with 11 or 22 complete data chirps. It uses a matched filter and the packet CRC, then compares unique results with verified TX inputs. Five of 15 recordings yielded a unique matching word. Ten yielded none. None of these packets earned delivery credit. This search has no established real-time cost or false-acceptance bound. It stays off the live control path.

In the whole-preferred run at slot 3,474, the estimated first reference position was sample 9.071. Valid alignments were −69 and −68, about 48 µs earlier at 1.625 MS/s. A negative position means the first reference began before the recording. The data still fit. The same slot also failed with similar timing metadata in [a separate run](evidence/rc/nap3.log), without saved samples.

The adaptive run missed slot 2,908 again. Unlike the [original incident](endurance.md#a-bad-channel-update-passed-crc), the receiver rejected it. The offline search found no CRC-valid word either. Comparing just the two known hypotheses across all offsets, the transmitted word scored 3,843,856 versus 2,540,763 for the historical wrong word. These are sums of absolute correlations over 11 symbols in arbitrary units. They describe this recording only. The original cause remains open.

All ten unresolved recordings were short. Even choosing the alignment with the fewest disagreements against the known TX symbols, the strongest bins differed in 1 to 10 of the 11 positions. For slot 2,908 the minimum was two disagreements with the TX word and eight with the historical wrong word. The maximum correlation score and the minimum number of disagreements can occur at different alignments. These comparisons use the answer key only after the blind search. They can't distinguish interference from clipping, carrier error or other causes.

## Reproduce

Run the integrity audit without any hardware. The last two commands also need NumPy.

```sh
python3 tests/check_rc_loss.py
python3 scripts/rc_report.py docs/evidence/rc
python3 scripts/soak_report.py docs/evidence/rc/whole-*.log
python3 scripts/soak_pll.py docs/evidence/rc/whole-*.log
.venv/bin/python tests/check_soak_iq.py
.venv/bin/python scripts/replay_misses.py docs/evidence/rc/miss-*.log
```

For a new isolated test, follow the [soak build, flash and control procedure](soak.md#reproduce) for UID `12345679`. Both boards need the dedicated soak images. Use a fresh log path for each run. These commands exercise the long test and the shorter sample collection separately.

```sh
scripts/run_soak.sh --shielded-no-actuators "$TX" "$RX" 12345679 16 .local/long-rc.log --recovery 1 --capture whole --nap 1
scripts/run_soak.sh --shielded-no-actuators "$TX" "$RX" 12345679 2 .local/missed-rc.log --recovery 1 --capture adaptive --loss-iq
```

A completed run exits 2 if either rate falls below 99.9%. Read its log with `scripts/soak_report.py`. To repeat the short comparisons use two cycles, omit `--loss-iq` and use the order above. For the capture series omit `--nap` and switch between `--capture adaptive` and `--capture whole`. For the wait series keep `--capture whole` and change only `--nap` (1 for timer sleep, 0 for active wait). The original capture series used the receiver at `dd09e75` before the added tracing. A new build includes tracing, so rerun both settings for comparison.

Claude Opus 5.6 reviewed the capture and readback code. The auditor now verifies the settings on either side of the recording and checks the receiver counters. The runner reads the delivery masks before the optional IQ dump and retries an empty diagnostic read once. The receiver can retransmit the most recent page and address individual sample chunks by index. Commands that change radio state are never retried by this readback path.

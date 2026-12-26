# How soon does the receiver update the controls?

[Captured bursts](evidence/acquisition/) · [Offline comparison](../scripts/acquisition_report.py) · [Earlier startup test](startup.md) · [Bench setup](bench.md#instrumented-validation)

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

The revised schedule leaves slot 14 for RC, removing 12 of the 42 extra syncs. Scheduled gaps remain at most 12 ms for primary controls and 64 ms per Wide auxiliary, before packet loss. At a different UID the number of extras can change. Only the exact public fixture command in the profile TX can select this schedule.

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

# Tests against ExpressLRS source

[Bench guide](bench.md)

`scripts/upstream_test.sh` builds unmodified ExpressLRS source on the host and compares it with [`main/link.c`](../main/link.c). It uses no board or radio.

```sh
scripts/fetch.sh --references        # once, for the two ExpressLRS trees
scripts/upstream_test.sh
scripts/upstream_test.sh --self-check
```

The script needs a C and C++17 compiler with AddressSanitizer and UndefinedBehaviorSanitizer. It stops if an upstream tree differs from [`sources.lock`](../sources.lock) or has local changes. Inputs come from a fixed-seed generator, so the output repeats exactly. Build products go in `.local/upstream-test`. Both modes were run with Apple clang 21 on Apple Silicon. Linux and GCC are untested.

`--self-check` puts 22 separate mistakes into copies of `link.c` and requires a failure for each one.

## What runs

| Tree | Revision |
|---|---|
| ExpressLRS 3.6.4 | `b61c9e24305b2f80046a5e0b3c4edf56c4f059a3` |
| ExpressLRS 4.x | `ae3e588bd24490777c651413b37b9572468883c5` |

Each version is built twice, with `TARGET_TX` and `TARGET_RX`. The 3.x RC checksum includes the hop slot only in those builds, so ExpressLRS's own `UNIT_TEST` build would miss it.

- **Whole files:** `OTA.cpp`, `crc.cpp`, `FHSS.cpp`, `random.cpp`, `common.cpp`, the stubborn sender and receiver, and 3.x `CRSF.cpp`.
- **Whole functions:** `tx_main.cpp`, `rx_main.cpp` and `CRSFRouter.cpp` cannot be built for a host. The script copies the functions it needs from them without edits and fails if a definition is missing or ambiguous.
- **Stand-ins:** radio driver, configuration, handset, timers, link quality counters and `options.h`. They are in [`tests/upstream`](../tests/upstream).

## What is compared

| Check | 3.x | 4.x |
|---|---|---|
| Hop table, 20,000 UIDs | identical | identical |
| All 2,048 values on each of 16 channels, for 16 nonces | 524,288 packets identical | 1,048,576 packets identical, ack bit 0 and 1 |
| ExpressLRS TX timer loop, 256 UIDs, 2,176 slots each: nonce, hop, frequency, sync, RC, CRC | 557,056 packets identical | 1,079,296 packets identical, telemetry off and 1:16 |
| ExpressLRS RX: cold start from one sync, then 1,216 slots with 10% loss, 256 UIDs | 280,348 packets decoded | 271,366 packets decoded |
| Sync from another UID | ignored | ignored |
| Handset RC frames built with the ExpressLRS channel layout and CRC, 1 in 8 damaged | 20,000 correct | 20,000 correct |
| `valid_downlink`: all nonces and packet types, every single-bit error, 64 UIDs | not supported | same decision as ExpressLRS |
| `crsf_stats` handset frame | not supported | 16,384 identical |
| Telemetry acknowledgment loop, 256 UIDs, 0 to 30% loss each way | not supported | 6,390 messages intact |

The UIDs include zero and all-ones bytes, sign bits, both IQ parities and random values. The acknowledgment loop runs the ExpressLRS sender against the same validation and reassembly calls as [`main/telemetry.c`](../main/telemetry.c). It also compares the acknowledgment bit with the ExpressLRS receiver class after every reply.

## Differences and gaps

The compared packet bytes matched. These tests run without RF.

- **4.x arming status byte.** The parser validates the optional byte as part of the frame CRC and ignores its value. All 256 byte values passed and all 256 corrupted frames were rejected. CH3 and CH5 remain clamped on the bench.
- **Transmit power.** `link.c` always sends zero. The ExpressLRS side is set to zero to match.
- **Sync timing.** By default, `link.c` sends one sync on slot 1 of every visit to the sync channel. ExpressLRS chooses sync slots by elapsed time and connection state. The test asks ExpressLRS for a sync at the same slot, so contents are compared but the choice of slot is not.
- **3.x telemetry.** `link.c` has none. It ignores the acknowledgment flag for 3.x.
- **Connection lock.** The RX test marks the link connected after the first sync. Receiver clock tracking, the tentative-to-connected delay and rate scanning are not run.
- **Receiver interrupt order.** The test calls the nonce, hop and reply steps in the order used by the ExpressLRS interrupt handlers. The handlers themselves are not run.
- **Not covered:** model match, binding, uplink data packets, other rates and switch modes, telemetry ratios other than off and 1:16, Gemini and diversity.
- **Outside this test:** LoRa modulation, IQ direction, real timing, RF, and the task code in `main/app.c`, `main/handset.c` and `main/telemetry.c`.


## Stock rate scan

The [4.x host model](../tests/upstream/rx.cpp) uses the upstream SX1280 rate table and integer dwell rule from [rx_main.cpp](https://github.com/ExpressLRS/ExpressLRS/blob/ae3e588bd24490777c651413b37b9572468883c5/src/src/rx_main.cpp). In a nominal disconnected ten-rate scan, the dwell at 250 Hz is 1,408 ms out of 13,435 ms. Only 3,968 of the 13,435 possible starting milliseconds overlap a sync instant at 0, 1,280 or 2,560 ms. This counts opportunities, not successful connections. A selected startup rate can be held longer. Loop overhead, phase corrections, tentative lock, reboots, sync airtime and scan extensions are outside the model. The same rate table gives disconnect and tentative timeouts of 3,000 and 2,500 ms. Neither predicts the flight controller's response to a loss of control.

[Original sanitizer and mutation test](evidence/validation/upstream.log) · [Early sync experiment](startup.md) · [Current test log](evidence/startup/upstream.log)

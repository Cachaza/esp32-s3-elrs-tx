# The wrong update at slot 2,908

[Analysis script](../scripts/incident.py) · [Checks](../tests/check_incident.py) · [Decoder harness](../tests/incident_fine.c) · [Original report](endurance.md#a-bad-channel-update-passed-crc)

**A damaged packet passing the receiver's 14-bit CRC is a plausible explanation.** The evidence points to the last stage of the S3 receiver's fine decoder, which tests up to eight words per packet. I reproduced this kind of failure offline with the receiver's own decoder. I did not reproduce the exact word, and the original samples were never recorded, so this is an inference.

## Evidence from the original log

| | Bytes |
| --- | --- |
| Scheduled, ACK set | `54 00 00 04 c0 bf 6b cd` |
| Received | `dc e8 0d 0d e2 bb e2 cf` |

**The received and scheduled words share a pattern.** Re-encoding both, nine of the first ten data tones are within two bins of a common −1 bin shift. No other word the generator can produce in the 3,840-slot run matches more than eight. The tones after the first eleven look unrelated, which fits a decoder that only had the first half of the packet.

**It was decoded on a slow path.** It took 2,923 µs from timestamp to decode. The packets around it took about 2,135 µs. The receiver switches to whole recordings for a second after any miss, and the following packets were still short, suggesting a short recording of 11 data symbols. That original build didn't log the decoder path. The table uses later builds with path tags and quick neighboring decodes.

| Path | Packets | Time in µs | 2,700 µs or more |
| --- | ---: | ---: | ---: |
| 1, first look | 13,423 | 2,058–3,108 | 2 |
| 2, wider look | 18 | 2,355–2,604 | 0 |
| 3, full search | 6 | 2,771–2,976 | 6 |

Path 3 is the best match. With only six examples this is strong but not conclusive, and a delayed first look is still possible.

## Alternatives

| Alternative | Result |
| --- | --- |
| Stale, repeated or reordered packet | Ruled out for this generator. The word matches none of its packets in any slot, with ACK set or clear. |
| Correct packet checked with the wrong nonce | Ruled out. Only nonce 92, the right one, validates this word. |
| ACK state | Ruled out. ACK only changes the expected word, and neighbors on both sides had it set. |
| Fixture or UART changed the channels before modulation | Unlikely. A cleanly sent word would normally pass the first look, and its tones wouldn't resemble the scheduled packet. That build logged no TX checksums, so I can't exclude it directly. |
| Another transmitter or wrong channel | Unlikely, for the same tone match. |
| Trace corruption | Unlikely. The stored word has a valid CRC for its slot. |

## Reproducing the mechanism

A short recording holds 64 message bits and two parity bits. The 14-bit CRC is almost the only check, and each extra word tested is another chance to pass. The signal check that follows compares tone strength, so a strong but damaged packet can pass it.

The harness compiles the pinned `elrs_fine.h` unmodified. It gives the live verdict on all 16 archived recordings I could compare: three accepted and 13 rejected. I then cut a clean slot 2,908 recording to short length, added synthetic interference and decoded 400,000 copies per type.

| Interference | Not decoded correctly | Wrong word accepted | Of those, arm or throttle set |
| --- | ---: | ---: | ---: |
| Noise | 251,655 | 50 | 38 |
| Burst | 253,316 | 74 | 55 |
| Single tone | 84,599 | 4 | 1 |

Path 3 produced 119 of the 128 wrong words, and 103 came from its seven alternative words. One example is `d4 8c 88 14 e0 ae 6b cd`.

Across 1.2 million deliberately impaired inputs, 94 wrong words had arm high or throttle above zero. The impairment mix is synthetic. These counts cannot predict the probability of a wrong update on a real link. [Full output](evidence/module/incident.log)

In a [new module test](module.md) the TX recorded the bytes sent to waveform generation at slot 2,908. They matched the expected packet with ACK set and the S3 receiver decoded those bytes. The original incident lacks this separate TX record.

## What this doesn't show

- What damaged the packet. Interference, clipping and a timing error remain possible.
- Which of the eight path 3 words was accepted.
- The behavior of a stock SX1280 receiver, which has a different decoder.
- The older decoder that sometimes runs after the fine one fails. The harness leaves it out.
- Bit-exact ESP32-S3 arithmetic. The vector kernels are scalar equivalents.

## What to try next

Compare the decoder with and without alternative candidate words on the same saved recordings. Measure the correctly recovered packets lost as well as false accepts. Keep the fixture guard and IQ snapshot in any subsequent hardware test. No live decoder change has been made.

## Reproduce

You need NumPy, a C compiler and the [pinned receiver source](../sources.lock).

```sh
.venv/bin/python tests/check_incident.py
.venv/bin/python scripts/incident.py --trials 400000
```

Seeds are fixed. Counts may differ slightly with another compiler or math library.

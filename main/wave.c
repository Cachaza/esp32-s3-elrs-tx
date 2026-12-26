// SPDX-License-Identifier: GPL-3.0-or-later
#include "wave.h"
#include <math.h>
#include <string.h>

static uint32_t iq(int i, int q) { return (i & 1023) | ((q & 1023) << 10); }

void wave_init(wave_t *w, bool positive) {
    // Two periods allow a shifted symbol to be copied in one operation.
    // 200 counts matches esp32-sdr-trx's published LoRa playback experiment.
    for (unsigned n = 0; n < 2 * PERIOD; ++n) {
        double t = n * 13.0 / (64 * 640);
        t -= floor(t);
        double angle = 3.141592653589793 * 64 * (t * t - t);
        int i = lround(200 * cos(angle)), q = lround((positive ? 200 : -200) * sin(angle));
        w->chirp[n] = iq(i, q);
        if (n < PERIOD) w->down[n] = iq(i, -q);
    }
}

void wave_packet(wave_t *w, const uint8_t data[8]) {
    // SX128x long interleaver, implicit length, CR 4/8. First transmit
    // bit 0 of each Hamming word, then bit 1, etc. The last SF6 group wraps to bits 1..4 (villimikko wave_codes).
    static const uint8_t code[] = {0,0xd1,0x72,0xa3,0xb4,0x65,0xc6,0x17,
                                  0xe8,0x39,0x9a,0x4b,0x5c,0x8d,0x2e,0xff};
    static const uint8_t whitening[] = {255,254,252,248,240,225,194,133};
    uint8_t sym[SEGMENTS] = {[14]=8, [15]=16, [19]=1, [20]=1};
    for (unsigned i = 0; i < 16; ++i) {
        uint8_t h = code[((data[i/2] ^ whitening[i/2]) >> (4*(i%2))) & 15];
        for (unsigned b = 0; b < 8; ++b) {
            unsigned k = 16*b + i;
            sym[21 + k/6] |= ((h >> b) & 1) << (k%6);
        }
    }
    sym[SEGMENTS-1] |= (sym[21] & 0x1e) << 1;
    unsigned chips = 0;
    for (unsigned i = 0; i < SEGMENTS; ++i) {
        unsigned v = sym[i];
        if (i >= 21) {
            v ^= v >> 1;
            v ^= v >> 2;
            v ^= v >> 4;
            v = (v + 1) & 63;
        }
        w->source[i] = (i >= 16 && i <= 18) ? w->down : w->chirp + (v*640 + 6)/13;
        chips += i == 18 ? 16 : 64;
        w->end[i] = (chips*640 + 6)/13;
    }
}

void wave_bank(const wave_t *w, unsigned bank, uint32_t *dst) {
    // Preserve elapsed time across the DAC rearm holes. Never restart a
    // symbol at a bank boundary, even when it straddles the seam.
    unsigned pos = bank * STRIDE, stop = pos + WORDS, i = 0;
    while (pos < stop && pos < FRAME) {
        while (pos >= w->end[i]) ++i;
        unsigned offset = pos - (i ? w->end[i-1] : 0);
        unsigned count = (w->end[i] < stop ? w->end[i] : stop) - pos;
        memcpy(dst, w->source[i] + offset, count * sizeof(*dst));
        dst += count;
        pos += count;
    }
    if (pos < stop) memset(dst, 0, (stop - pos) * sizeof(*dst));
}

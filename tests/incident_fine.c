// SPDX-License-Identifier: GPL-3.0-or-later
// Host replay of the pinned S3 receiver's fine decoder, for docs/incident.md.
// elrs_fine.h is compiled unmodified. This file supplies its vector kernels and
// repeats the three-look search from dual_worker() in elrs_cmd.h without the
// early exit, so every word that could reach the CRC is printed. The older
// decoder that sometimes follows a failed search is not modelled.
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

// Same layout as elrs_cmd.h: fine_soft spills from ref into buf.
static int16_t mem[1024] __attribute__((aligned(16)));
static int16_t spectra[8192] __attribute__((aligned(16)));
#define FINE_COS (mem + 768)
#define FINE_SETS 2
#define FINE_FAST
#define FINE_HOST
#define FINE_CLEAR_Q 5.f
#include "elrs_fine.h"

enum { SF = 6, CR = 8, M = 64, LIMIT = 8192, NARROW = 24, WIDE = 72 };

static int16_t sat(int v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : v; }

static void mul(const int16_t *q, const int16_t *r, int16_t *d, int n4, int shift) {
    for (int i = 0; i < 8 * n4; i += 2) {
        int32_t a = q[i], b = q[i+1], c = r[i], e = r[i+1];
        d[i] = (int16_t)((a * c - b * e) >> shift);
        d[i+1] = (int16_t)((a * e + b * c) >> shift);
    }
}

// Scalar form of s3_fft_rnd.S: halve every stage, +1 on each sum, bit-reversed output.
static void fft(int16_t *x, int n) {
    static int16_t w[128];
    static bool ready;
    if (!ready) {
        for (int j = 0; j < 64; ++j) {
            double turn = 0, bit = .5;
            for (int k = j; k; k >>= 1, bit /= 2) turn += (k & 1) * bit;
            w[2*j] = (int16_t)(32767 * cos(M_PI * turn));
            w[2*j+1] = (int16_t)(32767 * sin(M_PI * turn));
        }
        ready = true;
    }
    for (int half = n / 2, groups = 1; half; half >>= 1, groups <<= 1)
        for (int j = 0; j < groups; ++j) {
            const int32_t c = w[2*j], s = w[2*j+1];
            int16_t *a = x + 4 * half * j, *b = a + 2 * half;
            for (int i = 0; i < half; ++i, a += 2, b += 2) {
                const int re = (c * b[0] + s * b[1]) >> 16, im = (c * b[1] - s * b[0]) >> 16;
                const int ar = (a[0] * 32767) >> 16, ai = (a[1] * 32767) >> 16;
                b[0] = sat(ar - re); b[1] = sat(ai - im);
                a[0] = sat(sat(ar + re) + 1); a[1] = sat(sat(ai + im) + 1);
            }
        }
}

static unsigned reverse(unsigned v) {
    unsigned out = 0;
    for (int i = 0; i < 7; ++i) out |= (v >> i & 1) << (6 - i);
    return out;
}

static void show(int look, int candidate, bool gate, const uint8_t p[8]) {
    printf(" %d:%d:%d:", look + 1, candidate, gate);
    for (int i = 0; i < 8; ++i) printf("%02x", p[i]);
}

// One line per recording. Fields are path:candidate:signal_gate:word in search order.
int main(void) {
    struct { int32_t ny, tfix, cfo_milli, dt_milli; } h;
    static int16_t q[2 * LIMIT + 64];
    uint16_t *rv = (uint16_t *)(mem + 640);
    for (int k = 0; k < M; ++k) {
        rv[2*k] = 2 * reverse(k);
        rv[2*k+1] = 2 * reverse(M + k);
        mem[512 + k] = k;
    }
    const fine_mem_t m = {mem, mem + 256, (int32_t *)(void *)(mem + 512), rv, fft, mul, spectra};
    while (fread(&h, sizeof h, 1, stdin) == 1) {
        if (h.ny <= 0 || h.ny > LIMIT || fread(q, 4, h.ny, stdin) != (size_t)h.ny) return 2;
        const float cfo = h.cfo_milli / 1000.f, dt = h.dt_milli / 1000.f;
        const bool lost = h.tfix < -(2 << SF);
        fine_out_t o;
        fine_flags = 11 | 32;
        fine_decode(&m, q, h.ny, SF, CR, 8, h.tfix, NARROW + 2, cfo, &o);
        const float turn = fine_turn, time = fine_time;
        show(0, 0, o.clear > FINE_CLEAR_Q, o.p);

        fine_flags = 11 | (lost ? 160 : 32);
        fine_decode(&m, q, h.ny, SF, CR, 8, lost ? h.tfix + (int)lrintf(dt) : h.tfix, WIDE, cfo, &o);
        for (int k = 0; k < (lost ? 16 : 1); ++k) {
            if (k) fine_words(&o, SF, 8, k < 13 ? -k : k - 12);
            show(1, k, o.clear > FINE_CLEAR_Q, o.p);
        }

        fine_turn = turn; fine_time = time;
        fine_flags = 11 | 256;
        fine_decode(&m, q, h.ny, SF, CR, 8, h.tfix, NARROW + 2, cfo, &o);
        uint8_t first[8], word[8];
        memcpy(first, o.p, 8);
        for (int k = 0; k < 8; ++k) {
            memcpy(o.p, first, 8);
            if (k) { fine_try(&o, 16, k, word); memcpy(o.p, word, 8); }
            show(2, k, fine_real(&m, SF, CR, &o), o.p);
        }
        putchar('\n');
    }
    return ferror(stdin) || !feof(stdin);
}

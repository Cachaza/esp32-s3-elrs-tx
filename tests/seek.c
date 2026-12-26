// SPDX-License-Identifier: GPL-3.0-or-later
// Neon SF6 probe simulation. Uses filtered IQ, without the S3 analog front end.
#define ELRS_SLOW_HOST 1
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "link.h"
#include "wave.h"
#include "elrs_slow.h"

#define FS_TX    40000000.0
#define FS_CH    1625000.0
#define SFD_SAMP (16 * 128)   // 14 preamble + 2 sync chirps at 128 samp/sym (1.625 MS/s)

static uint64_t rng_state = 0x9e3779b97f4a7c15ULL;
static double rand_u(void) {
    uint64_t x = rng_state;
    x ^= x >> 12; x ^= x << 25; x ^= x >> 27;
    rng_state = x;
    return (double)(x * 2685821657736338717ULL) / (double)UINT64_MAX;
}
static double rand_n(void) {
    double u1 = rand_u(); if (u1 < 1e-12) u1 = 1e-12;
    double u2 = rand_u();
    return sqrt(-2.0 * log(u1)) * cos(6.283185307179586 * u2);
}

static inline int16_t clamp16(double v) {
    if (v > 32767.0) return 32767;
    if (v < -32768.0) return -32768;
    return (int16_t)lrint(v);
}

// Render a 250 Hz SF6 CR4/8 packet from main/wave.c into 1.625 MS/s int16 I/Q
// starting at sample offset start_samp in buf[0..buf_len-1], with optional
// frequency offset df_hz (e.g. +1e6 for adjacent channel), amplitude scale,
// mirror flag, and additive Gaussian noise.
static void render_packet(int16_t *buf, int buf_len, const uint8_t pkt[8],
                          bool tx_positive, int start_samp, double amp,
                          double df_hz, double noise_sigma, bool rx_mirror) {
    static wave_t w;
    wave_init(&w, tx_positive);
    wave_packet(&w, pkt);
    // Generate continuous 40 MS/s packet (without DAC rearm holes)
    static int16_t tx_i[FRAME], tx_q[FRAME];
    unsigned pos = 0, seg = 0;
    while (pos < FRAME) {
        while (seg < SEGMENTS && pos >= w.end[seg]) ++seg;
        if (seg >= SEGMENTS) break;
        unsigned off = pos - (seg ? w.end[seg - 1] : 0);
        uint32_t word = w.source[seg][off];
        int i = (int32_t)(word << 22) >> 22;
        int q = (int32_t)(word << 12) >> 22;
        tx_i[pos] = (int16_t)i;
        tx_q[pos] = (int16_t)q;
        ++pos;
    }
    // Resample 40 MS/s -> 1.625 MS/s with a 25-tap boxcar (nearest integer to the sample-rate ratio)
    // as an approximation to the board filter.
    const double ratio = FS_TX / FS_CH;
    for (int k = 0; k < buf_len; ++k) {
        double fi = 0.0, fq = 0.0;
        int rel = k - start_samp;
        if (rel >= 0) {
            double center = (rel + 0.5) * ratio;
            int c0 = (int)floor(center) - 12;
            double acc_i = 0.0, acc_q = 0.0;
            for (int t = 0; t < 25; ++t) {
                int idx = c0 + t;
                if (idx >= 0 && idx < (int)FRAME) {
                    double ph = 6.283185307179586 * df_hz * ((double)idx / FS_TX);
                    double c = cos(ph), s = sin(ph);
                    double si = (double)tx_i[idx], sq = (double)tx_q[idx];
                    acc_i += si * c - sq * s;
                    acc_q += si * s + sq * c;
                }
            }
            fi = (acc_i / 25.0) * amp;
            fq = (acc_q / 25.0) * amp;
        }
        // Apply receiver mirror if needed (even u5)
        if (rx_mirror) fq = -fq;
        fi += noise_sigma * rand_n();
        fq += noise_sigma * rand_n();
        buf[2 * k] = clamp16(fi);
        buf[2 * k + 1] = clamp16(fq);
    }
}

#include "probe_detect.h"

static int test_phase_sweep(const uint8_t uid[4], double amp, double noise_sigma,
                            const char *label) {
    link_t l;
    link_init(&l, uid, 4);
    l.telemetry = true;
    rc_t rc = {0};
    uint8_t pkt[8];
    packet(&l, 1, &rc, pkt);
    const bool tx_pos = (uid[3] & 1) != 0;   // v4.c: wave_init(&w, uid5 & 1)
    const bool rx_mirror = (uid[3] & 1) == 0;
    const int probe_ny = 326;
    const int stream_ny = 6000;
    const int total_ny = 14000;
    static int16_t sig[2 * 14000];
    int caught = 0, total = 0;
    // Sweep arrival phase across full 430 us probe cycle in 10 us steps.
    for (int phase_us = 0; phase_us < 440; phase_us += 10) {
        total++;
        // Prime slow_quiet with clean noise before the packet
        slow_quiet = 0;
        const int pkt_start = 2500;
        render_packet(sig, total_ny, pkt, tx_pos, pkt_start, amp, 0.0, noise_sigma, rx_mirror);
        slow_quiet_update(sig, 2000);
        // Probe loop: 208 us capture every 430 us, starting before pkt_start
        int probe_period = (int)lrint(430.0 * 1.625);
        int switch_samp  = (int)lrint(180.0 * 1.625);
        int t = pkt_start - probe_period + (int)lrint(phase_us * 1.625);
        int trig_at = -1;
        for (int iter = 0; iter < 6 && t + probe_ny <= total_ny; ++iter, t += probe_period) {
            if (probe_detect(sig + 2 * t, probe_ny)) {
                trig_at = t + probe_ny + switch_samp;
                break;
            }
        }
        if (trig_at < 0 || trig_at + stream_ny > total_ny) continue;
        const int16_t *st = sig + 2 * trig_at;
        float sc = 0;
        int tsfd = slow_find(st, stream_ny, 6, &sc);
        if (tsfd < 0) continue;
        const slow_fmt_t fmt = {6, 8, 8};
        const int N = 128;
        int t_fix = tsfd + 9 * N / 4;
        int win = N / 16;
        if (t_fix + win + (slow_fixed(6) + slow_symbols(&fmt)) * N > stream_ny) continue;
        slow_out_t o;
        if (!slow_decode(st, stream_ny, &fmt, t_fix, win, &o)) continue;
        if (!(o.score > 1.6f * (.69f * 6 + .6f) && slow_own(st, o.t_fix, o.t_fix + 8 * N, 6, o.score * 1.25f)))
            continue;
        if (memcmp(o.p, pkt, sizeof pkt)!=0) continue;
        int est_sfd = trig_at + (o.t_fix - 9 * N / 4);
        int true_sfd = pkt_start + SFD_SAMP;
        int err = abs(est_sfd - true_sfd);
        // At most half the 15 us tracking window at 1.625 MS/s.
        if (err > 12) {
            fprintf(stderr, "%s phase=%d: sfd error %d samples\n", label, phase_us, err);
            return 1;
        }
        caught++;
    }
    printf("%s: caught %d/%d\n", label, caught, total);
    if (caught != total) {
        fprintf(stderr, "FAIL %s: %d/%d\n", label, caught, total);
        return 1;
    }
    return 0;
}

static int test_noise_and_adjacent(void) {
    const uint8_t uid[4] = {0x12, 0x34, 0x56, 0x79};
    static int16_t buf[2 * 6000];
    int probe_fp = 0, find_fp = 0;
    for (int trial = 0; trial < 2000; ++trial) {
        for (int k = 0; k < 2 * 326; ++k) buf[k] = clamp16(400.0 * rand_n());
        if (probe_detect(buf, 326)) probe_fp++;
    }
    for (int trial = 0; trial < 50; ++trial) {
        for (int k = 0; k < 2 * 6000; ++k) buf[k] = clamp16(400.0 * rand_n());
        float sc = 0;
        if (slow_find(buf, 6000, 6, &sc) >= 0) find_fp++;
    }
    printf("noise: probe_fp=%d/2000 find_fp=%d/50\n", probe_fp, find_fp);
    if (probe_fp != 0 || find_fp != 0) return 1;

    // Strong adjacent-channel (+1.0 MHz) packet must NOT produce a valid SYNC lock
    link_t l;
    link_init(&l, uid, 4);
    l.telemetry = true;
    rc_t rc = {0};
    uint8_t pkt[8];
    packet(&l, 1, &rc, pkt);
    slow_quiet = 0;
    render_packet(buf, 6000, pkt, true, 600, 10.0, 1000000.0, 40.0, false);
    slow_quiet_update(buf, 512);
    float sc = 0;
    int tsfd = slow_find(buf, 6000, 6, &sc);
    if (tsfd >= 0) {
        const slow_fmt_t fmt = {6, 8, 8};
        slow_out_t o;
        if (slow_decode(buf, 6000, &fmt, tsfd + 288, 8, &o) && memcmp(o.p, pkt, sizeof pkt)==0) {
            fprintf(stderr, "FAIL adjacent channel produced valid SYNC\n");
            return 1;
        }
    }
    printf("adjacent_channel: rejected\n");
    return 0;
}

int main(void) {
    const uint8_t uid_odd[4]  = {0x12, 0x34, 0x56, 0x79};
    const uint8_t uid_even[4] = {0x12, 0x34, 0x56, 0x78};
    // Fixed regression vectors, amplitude scale and noise sigma per I/Q component.
    if (test_phase_sweep(uid_odd,  10.0,  200.0, "high_snr_odd"))  return 1;
    if (test_phase_sweep(uid_even, 10.0,  200.0, "high_snr_even")) return 1;
    // Lower amplitude and 5x the noise. No calibrated SNR is implied.
    if (test_phase_sweep(uid_odd,   7.0, 1000.0, "weak_snr_odd"))  return 1;
    if (test_noise_and_adjacent()) return 1;
    printf("DSP_ALL_OK\n");
    return 0;
}

// SPDX-License-Identifier: GPL-3.0-or-later
// Differential tests for the ESP32-S3 telemetry capture decimation kernel.
// Compares both the portable scalar fallback and an instruction-accurate model
// of the ESP32-S3 PIE SIMD loop (with strict 16-byte alignment and segment-bounds
// checking) against the verbatim original main/telemetry.c reference loop.
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Include telemetry_filter.h with the PIE simulator hook enabled so every
// instruction of the ESP32-S3 PIE assembly (and all prologue/epilogue/seam logic)
// is exercised on the host.
#define TELEMETRY_FILTER_SIM_PIE 1
#include "telemetry_filter.h"

// Bounds tracker for the active segment so the PIE simulator can assert that no
// aligned or unaligned 128-bit load ever reads outside [seg_lo, seg_hi).
static uintptr_t g_seg_lo, g_seg_hi;
static bool g_vsr_logical;
static uint64_t g_pie_aligned_iters, g_pie_unaligned_iters;

typedef union {
    uint8_t  u8[16];
    int16_t  s16[8];
    uint16_t u16[8];
    int32_t  s32[4];
    uint32_t u32[4];
} qreg_t;

static int32_t sat32(int64_t v) {
    if (v > INT32_MAX) return INT32_MAX;
    if (v < INT32_MIN) return INT32_MIN;
    return (int32_t)v;
}

static int16_t sat16(int32_t v) {
    if (v > INT16_MAX) return INT16_MAX;
    if (v < INT16_MIN) return INT16_MIN;
    return (int16_t)v;
}

static qreg_t sim_zero_q(void) {
    qreg_t r;
    memset(&r, 0, sizeof(r));
    return r;
}

static void sim_check_read16(uintptr_t addr) {
    assert((addr & 15u) == 0u);
    assert(addr >= g_seg_lo);
    assert(addr + 16u <= g_seg_hi);
}

static qreg_t sim_vld_128_ip(const uint32_t **p, int32_t imm) {
    uintptr_t a = (uintptr_t)(*p);
    assert((a & 15u) == 0u);
    assert((imm & 15) == 0);
    sim_check_read16(a);
    qreg_t r;
    memcpy(r.u8, (const void *)a, 16u);
    *p = (const uint32_t *)(a + (intptr_t)imm);
    return r;
}

static qreg_t sim_ld_128_usar_ip(const uint32_t **p, int32_t imm, uint8_t *sar_byte) {
    uintptr_t a = (uintptr_t)(*p);
    *sar_byte = (uint8_t)(a & 15u);
    uintptr_t aligned = a & ~(uintptr_t)15u;
    sim_check_read16(aligned);
    qreg_t r;
    memcpy(r.u8, (const void *)aligned, 16u);
    *p = (const uint32_t *)(a + (intptr_t)imm);
    return r;
}

static qreg_t sim_src_q(qreg_t q_lo, qreg_t q_hi, uint8_t sar_byte) {
    assert(sar_byte < 16u);
    uint8_t cat[32];
    memcpy(cat, q_lo.u8, 16u);
    memcpy(cat + 16, q_hi.u8, 16u);
    qreg_t r;
    memcpy(r.u8, cat + sar_byte, 16u);
    return r;
}

static void sim_src_q_ld_ip(qreg_t *qu, const uint32_t **p, int32_t imm,
                            qreg_t *qs0, qreg_t qs1, uint8_t sar_byte) {
    qreg_t shifted = sim_src_q(*qs0, qs1, sar_byte);
    uintptr_t a = (uintptr_t)(*p);
    uintptr_t aligned = a & ~(uintptr_t)15u;
    sim_check_read16(aligned);
    qreg_t loaded;
    memcpy(loaded.u8, (const void *)aligned, 16u);
    *p = (const uint32_t *)(a + (intptr_t)imm);
    *qs0 = shifted;
    *qu = loaded;
}

static qreg_t sim_vldbc_32_ip(const uint32_t **kp, int32_t imm) {
    uintptr_t a = (uintptr_t)(*kp);
    assert((a & 3u) == 0u);
    uint32_t v = **kp;
    *kp = (const uint32_t *)(a + (intptr_t)imm);
    qreg_t r;
    for (int i = 0; i < 4; ++i) r.u32[i] = v;
    return r;
}

static qreg_t sim_xorq(qreg_t a, qreg_t b) {
    qreg_t r;
    for (int i = 0; i < 4; ++i) r.u32[i] = a.u32[i] ^ b.u32[i];
    return r;
}

static qreg_t sim_andq(qreg_t a, qreg_t b) {
    qreg_t r;
    for (int i = 0; i < 4; ++i) r.u32[i] = a.u32[i] & b.u32[i];
    return r;
}

static void sim_vunzip_32(qreg_t *a, qreg_t *b) {
    qreg_t ra, rb;
    ra.u32[0] = a->u32[0]; ra.u32[1] = a->u32[2];
    ra.u32[2] = b->u32[0]; ra.u32[3] = b->u32[2];
    rb.u32[0] = a->u32[1]; rb.u32[1] = a->u32[3];
    rb.u32[2] = b->u32[1]; rb.u32[3] = b->u32[3];
    *a = ra;
    *b = rb;
}

static void sim_vzip_32(qreg_t *a, qreg_t *b) {
    qreg_t ra, rb;
    ra.u32[0] = a->u32[0]; ra.u32[1] = b->u32[0];
    ra.u32[2] = a->u32[1]; ra.u32[3] = b->u32[1];
    rb.u32[0] = a->u32[2]; rb.u32[1] = b->u32[2];
    rb.u32[2] = a->u32[3]; rb.u32[3] = b->u32[3];
    *a = ra;
    *b = rb;
}

static void sim_vunzip_16(qreg_t *a, qreg_t *b) {
    qreg_t ra, rb;
    for (int i = 0; i < 4; ++i) {
        ra.u16[i]     = a->u16[2 * i];
        ra.u16[4 + i] = b->u16[2 * i];
        rb.u16[i]     = a->u16[2 * i + 1];
        rb.u16[4 + i] = b->u16[2 * i + 1];
    }
    *a = ra;
    *b = rb;
}

static qreg_t sim_vsr_32(qreg_t a, unsigned sar) {
    qreg_t r;
    unsigned sh = sar & 31u;
    for (int i = 0; i < 4; ++i) {
        if (g_vsr_logical) r.u32[i] = a.u32[i] >> sh;
        else               r.s32[i] = a.s32[i] >> sh;
    }
    return r;
}

static qreg_t sim_vadds_s32(qreg_t a, qreg_t b) {
    qreg_t r;
    for (int i = 0; i < 4; ++i) r.s32[i] = sat32((int64_t)a.s32[i] + (int64_t)b.s32[i]);
    return r;
}

static qreg_t sim_vsubs_s32(qreg_t a, qreg_t b) {
    qreg_t r;
    for (int i = 0; i < 4; ++i) r.s32[i] = sat32((int64_t)a.s32[i] - (int64_t)b.s32[i]);
    return r;
}

static qreg_t sim_vsubs_s16(qreg_t a, qreg_t b) {
    qreg_t r;
    for (int i = 0; i < 8; ++i) r.s16[i] = sat16((int32_t)a.s16[i] - (int32_t)b.s16[i]);
    return r;
}

static qreg_t sim_vmax_s16(qreg_t a, qreg_t b) {
    qreg_t r;
    for (int i = 0; i < 8; ++i) r.s16[i] = a.s16[i] > b.s16[i] ? a.s16[i] : b.s16[i];
    return r;
}

static qreg_t sim_vmin_s16(qreg_t a, qreg_t b) {
    qreg_t r;
    for (int i = 0; i < 8; ++i) r.s16[i] = a.s16[i] < b.s16[i] ? a.s16[i] : b.s16[i];
    return r;
}

static void sim_vst_128_ip(qreg_t v, iq16_t **out, int32_t imm) {
    uintptr_t a = (uintptr_t)(*out);
    assert((a & 15u) == 0u);
    assert((imm & 15) == 0);
    memcpy((void *)a, v.u8, 16u);
    *out = (iq16_t *)(a + (intptr_t)imm);
}

// 1-to-1 instruction-level mirror of TELEMETRY_PIE_LOOP in main/telemetry_filter.h.
static void sim_pie_run(const uint32_t *p, iq16_t *out, unsigned n4,
                        bool aligned, bool invert_im, unsigned *peak) {
    static const uint32_t k_consts[2] = { 0x00080200u, 0x000003FFu };
    _Alignas(16) int16_t buf[8];
    const uint32_t *kp = k_consts;
    const uint32_t *p_start = p;
    iq16_t *out_start = out;
    qreg_t q0, q1, q2, q3, q4, q5, q6, q7, spill;
    uint8_t sar_byte = 0;
    const unsigned sar = 10u;

    assert(((uintptr_t)out & 15u) == 0u);
    if (aligned) assert(((uintptr_t)p & 15u) == 0u);
    else         assert(((uintptr_t)p & 15u) != 0u);

    q6 = sim_zero_q();
    q7 = sim_zero_q();

    for (unsigned it = 0u; it < n4; ++it) {
        if (aligned) {
            q0 = sim_vld_128_ip(&p, 32);
            q1 = sim_vld_128_ip(&p, 32);
            q2 = sim_vld_128_ip(&p, 32);
            q4 = sim_vldbc_32_ip(&kp, 4);
            q3 = sim_vld_128_ip(&p, 32);
            q0 = sim_xorq(q0, q4);
            q1 = sim_xorq(q1, q4);
            q2 = sim_xorq(q2, q4);
            q3 = sim_xorq(q3, q4);
            sim_vunzip_32(&q0, &q1);
            sim_vunzip_32(&q2, &q3);
        } else {
            q0 = sim_ld_128_usar_ip(&p, 16, &sar_byte);
            q5 = sim_ld_128_usar_ip(&p, 16, &sar_byte);
            q4 = sim_vldbc_32_ip(&kp, 4);
            sim_src_q_ld_ip(&q1, &p, 16, &q0, q5, sar_byte);
            q5 = sim_ld_128_usar_ip(&p, 16, &sar_byte);
            q0 = sim_xorq(q0, q4);
            sim_src_q_ld_ip(&q2, &p, 16, &q1, q5, sar_byte);
            q5 = sim_ld_128_usar_ip(&p, 16, &sar_byte);
            q1 = sim_xorq(q1, q4);
            sim_src_q_ld_ip(&q3, &p, 16, &q2, q5, sar_byte);
            q5 = sim_ld_128_usar_ip(&p, 16, &sar_byte);
            q2 = sim_xorq(q2, q4);
            q3 = sim_src_q(q3, q5, sar_byte);
            sim_vunzip_32(&q0, &q1);
            q3 = sim_xorq(q3, q4);
            sim_vunzip_32(&q2, &q3);
        }

        sim_vunzip_32(&q0, &q2);
        sim_vunzip_32(&q1, &q3);
        q5 = sim_vldbc_32_ip(&kp, -4);
        assert(kp == k_consts);
        spill = q3;
        q4 = sim_andq(q0, q5);
        q3 = sim_andq(q2, q5);
        q4 = sim_vsubs_s32(q4, q3);
        q0 = sim_vsr_32(q0, sar);
        q2 = sim_vsr_32(q2, sar);
        q0 = sim_andq(q0, q5);
        q2 = sim_andq(q2, q5);
        q0 = sim_vsubs_s32(q0, q2);
        q3 = spill;
        q2 = sim_andq(q1, q5);
        q0 = sim_vadds_s32(q0, q2);
        q2 = sim_andq(q3, q5);
        q0 = sim_vsubs_s32(q0, q2);
        q1 = sim_vsr_32(q1, sar);
        q3 = sim_vsr_32(q3, sar);
        q1 = sim_andq(q1, q5);
        q3 = sim_andq(q3, q5);
        q1 = sim_vsubs_s32(q1, q3);
        if (invert_im) q4 = sim_vsubs_s32(q1, q4);
        else           q4 = sim_vsubs_s32(q4, q1);
        sim_vzip_32(&q0, &q4);
        sim_vunzip_16(&q0, &q4);
        q6 = sim_vmax_s16(q6, q0);
        q7 = sim_vmin_s16(q7, q0);
        sim_vst_128_ip(q0, &out, 16);
    }

    assert(p == p_start + (size_t)n4 * 32u);
    assert(out == out_start + (size_t)n4 * 4u);

    q0 = sim_zero_q();
    q7 = sim_vsubs_s16(q0, q7);
    q6 = sim_vmax_s16(q6, q7);
    memcpy(buf, q6.u8, 16u);

    unsigned pk = *peak;
    for (unsigned j = 0u; j < 8u; ++j) {
        unsigned v = (unsigned)buf[j];
        if (v > pk) pk = v;
    }
    *peak = pk;
}

static void telemetry_pie_aligned(
    const uint32_t *p, iq16_t *out, unsigned n4, bool invert_im, unsigned *peak) {
    g_pie_aligned_iters += n4;
    sim_pie_run(p, out, n4, true, invert_im, peak);
}

static void telemetry_pie_unaligned(
    const uint32_t *p, iq16_t *out, unsigned n4, bool invert_im, unsigned *peak) {
    g_pie_unaligned_iters += n4;
    sim_pie_run(p, out, n4, false, invert_im, peak);
}

// Verbatim original reference implementation from main/telemetry.c (baseline 962df9e).
static inline int16_t ref_rx_i(uint32_t word) {
    return (int16_t)((int32_t)(word << 12) >> 22);
}
static inline int16_t ref_rx_q(uint32_t word) {
    return (int16_t)((int32_t)(word << 22) >> 22);
}

static void ref_decimate(const telemetry_seg_t *segs, unsigned nsegs,
                         iq16_t *iq_out, unsigned max_out, bool invert_im,
                         unsigned *size_out, unsigned *peak_out) {
    unsigned size = 0;
    unsigned peak = 0;
    unsigned skip = 0;
    for (unsigned i = 0; i < nsegs; ++i) {
        const uint32_t *p = segs[i].words;
        unsigned len = segs[i].count;
        unsigned at = skip;
        for (; at < len && size < max_out; at += 8) {
            uint32_t a = p[at], b = 0, c = 0, d = 0;
            if (at + 3 < len) { b = p[at + 1]; c = p[at + 2]; d = p[at + 3]; }
            int re = ref_rx_i(a) + ref_rx_q(b) - ref_rx_i(c) - ref_rx_q(d);
            int im = ref_rx_q(a) - ref_rx_i(b) - ref_rx_q(c) + ref_rx_i(d);
            if (invert_im) im = -im;
            iq_out[size++] = (iq16_t){ (int16_t)re, (int16_t)im };
            if ((unsigned)abs(re) > peak) peak = (unsigned)abs(re);
            if ((unsigned)abs(im) > peak) peak = (unsigned)abs(im);
        }
        skip = at - len;
    }
    *size_out = size;
    *peak_out = peak;
}

// Pure portable scalar reference (no PIE hook), identical to the non-PIE path.
static void scalar_decimate(const telemetry_seg_t *segs, unsigned nsegs,
                            iq16_t *iq_out, unsigned max_out, bool invert_im,
                            unsigned *size_out, unsigned *peak_out) {
    unsigned size = 0u, peak = 0u, skip = 0u;
    for (unsigned i = 0u; i < nsegs; ++i) {
        const uint32_t *p = segs[i].words;
        uint32_t len = segs[i].count;
        if (size >= max_out) continue;
        unsigned at = skip;
        if (at >= len) { skip = at - len; continue; }
        while (at < len && len - at > 3u && size < max_out) {
            telemetry_scalar_group(p + at, iq_out + size, &peak, invert_im);
            ++size;
            at += 8u;
        }
        if (at < len && size < max_out) {
            telemetry_scalar_short(p[at], iq_out + size, &peak, invert_im);
            ++size;
            at += 8u;
        }
        skip = at - len;
    }
    *size_out = size;
    *peak_out = peak;
}

static uint64_t rng_state = 0x9e3779b97f4a7c15ULL;
static uint32_t xorshift32(void) {
    uint64_t x = rng_state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    rng_state = x;
    return (uint32_t)((x * 2685821657736338717ULL) >> 32);
}

static uint32_t pack_iq(int16_t i_val, int16_t q_val, uint32_t upper12) {
    return ((upper12 & 0xFFFu) << 20)
         | (((uint32_t)i_val & 0x3FFu) << 10)
         | ((uint32_t)q_val & 0x3FFu);
}

enum { MAX_OUT_CAP = 4096, CANARY_PAD = 16 };
static _Alignas(16) iq16_t g_ref_out[MAX_OUT_CAP];
static _Alignas(16) iq16_t g_dut_buf[MAX_OUT_CAP + 2 * CANARY_PAD];
static _Alignas(16) iq16_t g_sca_out[MAX_OUT_CAP];
static uint64_t g_cases_checked;

static void check_span_with_out(const telemetry_seg_t *segs, unsigned nsegs,
                                unsigned max_out, bool invert_im,
                                unsigned out_elem_offset, bool byte_misalign2) {
    assert(max_out <= MAX_OUT_CAP);
    assert(out_elem_offset < 4u);

    unsigned ref_size = 0, ref_peak = 0;
    ref_decimate(segs, nsegs, g_ref_out, max_out, invert_im, &ref_size, &ref_peak);

    // Fill output buffer with distinct canary pattern so any out-of-bounds write fails.
    const iq16_t canary = { (int16_t)0x5AA5, (int16_t)-0x3CC3 };
    for (unsigned i = 0; i < MAX_OUT_CAP + 2 * CANARY_PAD; ++i) g_dut_buf[i] = canary;

    iq16_t *dut_out = g_dut_buf + CANARY_PAD + out_elem_offset;
    uint8_t *raw_ptr = (uint8_t *)dut_out + (byte_misalign2 ? 2u : 0u);
    iq16_t *test_out = (iq16_t *)raw_ptr;

    for (int shift_mode = 0; shift_mode < 2; ++shift_mode) {
        g_vsr_logical = (shift_mode != 0);
        if (byte_misalign2 && shift_mode > 0) break;

        for (unsigned i = 0; i < MAX_OUT_CAP + 2 * CANARY_PAD; ++i) g_dut_buf[i] = canary;

        unsigned dut_size = 0u, dut_peak = 0u, skip = 0u;
        for (unsigned s = 0u; s < nsegs; ++s) {
            g_seg_lo = (uintptr_t)segs[s].words;
            g_seg_hi = (uintptr_t)(segs[s].words + segs[s].count);
            telemetry_decimate_seg(segs[s].words, segs[s].count, &skip,
                                   test_out, &dut_size, max_out, &dut_peak, invert_im);
        }

        assert(dut_size == ref_size);
        assert(dut_peak == ref_peak);
        for (unsigned k = 0; k < ref_size; ++k) {
            iq16_t got;
            memcpy(&got, raw_ptr + k * sizeof(iq16_t), sizeof(got));
            assert(got.re == g_ref_out[k].re);
            assert(got.im == g_ref_out[k].im);
        }

        // Verify canaries before and after written region (when not 2-byte shifted).
        if (!byte_misalign2) {
            for (unsigned i = 0; i < CANARY_PAD + out_elem_offset; ++i) {
                assert(g_dut_buf[i].re == canary.re && g_dut_buf[i].im == canary.im);
            }
            for (unsigned i = CANARY_PAD + out_elem_offset + ref_size;
                 i < MAX_OUT_CAP + 2 * CANARY_PAD; ++i) {
                assert(g_dut_buf[i].re == canary.re && g_dut_buf[i].im == canary.im);
            }
        }
    }

    // Also verify the pure scalar path.
    unsigned sca_size = 0, sca_peak = 0;
    scalar_decimate(segs, nsegs, g_sca_out, max_out, invert_im, &sca_size, &sca_peak);
    assert(sca_size == ref_size);
    assert(sca_peak == ref_peak);
    for (unsigned k = 0; k < ref_size; ++k) {
        assert(g_sca_out[k].re == g_ref_out[k].re);
        assert(g_sca_out[k].im == g_ref_out[k].im);
    }

    ++g_cases_checked;
}

static void check_span(const telemetry_seg_t *segs, unsigned nsegs, unsigned max_out) {
    for (int inv = 0; inv < 2; ++inv) {
        check_span_with_out(segs, nsegs, max_out, inv != 0, 0u, false);
    }
}

static void test_extremes(void) {
    _Alignas(16) uint32_t words[256 + 4];
    const int16_t vals[] = { -512, -511, -256, -1, 0, 1, 255, 511 };
    const uint32_t uppers[] = { 0x000u, 0xFFFu, 0x800u, 0x555u, 0xAAAu, 0x123u };

    // 1. All zeros -> peak == 0.
    memset(words, 0, sizeof(words));
    for (unsigned off = 0; off < 4; ++off) {
        telemetry_seg_t seg = { words + off, 256u };
        check_span(&seg, 1, 32);
    }

    // 2. All 0xFFFFFFFF (I=-1, Q=-1, upper=0xFFF).
    memset(words, 0xFF, sizeof(words));
    for (unsigned off = 0; off < 4; ++off) {
        telemetry_seg_t seg = { words + off, 256u };
        check_span(&seg, 1, 32);
    }

    // 3. Peak = +2046 and -2046 on both re and im, with varied upper garbage bits.
    for (unsigned g = 0; g < 32; ++g) {
        uint32_t u = uppers[g % 6];
        // Group attaining max |re|=2046, |im|=2046 with alternating signs.
        if (g & 1) {
            words[g * 8 + 0] = pack_iq( 511,  511, u);
            words[g * 8 + 1] = pack_iq(-512,  511, u ^ 0xFFFu);
            words[g * 8 + 2] = pack_iq(-512, -512, u ^ 0xA5Au);
            words[g * 8 + 3] = pack_iq( 511, -512, u ^ 0x5A5u);
        } else {
            words[g * 8 + 0] = pack_iq(-512, -512, u ^ 0xFFFu);
            words[g * 8 + 1] = pack_iq( 511, -512, u);
            words[g * 8 + 2] = pack_iq( 511,  511, u ^ 0x5A5u);
            words[g * 8 + 3] = pack_iq(-512,  511, u ^ 0xA5Au);
        }
        // Dropped words 4..7 filled with adversarial values to prove they are ignored.
        for (unsigned j = 4; j < 8; ++j) words[g * 8 + j] = 0xDEADBEEFu ^ (g * 17u + j);
    }
    for (unsigned off = 0; off < 4; ++off) {
        for (unsigned out_off = 0; out_off < 4; ++out_off) {
            telemetry_seg_t seg = { words + off, 252u };
            for (int inv = 0; inv < 2; ++inv) {
                check_span_with_out(&seg, 1, 32, inv != 0, out_off, false);
            }
        }
        // Also verify 2-byte misaligned output pointer safely falls back without faulting.
        telemetry_seg_t seg = { words + off, 252u };
        check_span_with_out(&seg, 1, 32, false, 0u, true);
        check_span_with_out(&seg, 1, 32, true,  0u, true);
    }

    // 4. Exhaustive combination sweep of extremal 10-bit values in a single group + short tail.
    unsigned idx = 0;
    for (unsigned ia = 0; ia < 8; ++ia) {
        for (unsigned qb = 0; qb < 8; ++qb) {
            words[idx++] = pack_iq(vals[ia], vals[(ia + 3) & 7], xorshift32());
            words[idx++] = pack_iq(vals[(qb + 5) & 7], vals[qb], xorshift32());
            words[idx++] = pack_iq(vals[7 - ia], vals[(ia + qb) & 7], xorshift32());
            words[idx++] = pack_iq(vals[7 - qb], vals[(ia ^ qb) & 7], xorshift32());
            for (unsigned j = 0; j < 4; ++j) words[idx++] = xorshift32();
            if (idx >= 248) {
                telemetry_seg_t seg = { words, idx };
                check_span(&seg, 1, 64);
                idx = 0;
            }
        }
    }
    if (idx) {
        telemetry_seg_t seg = { words, idx };
        check_span(&seg, 1, 64);
    }
}

static void test_lengths_and_short_tails(void) {
    _Alignas(16) uint32_t raw[200];
    for (unsigned i = 0; i < 200; ++i) raw[i] = xorshift32();

    // Exhaustively test every single-segment length 0..160 at all 4 word alignments mod 16
    // and all 4 output alignments mod 16.
    for (unsigned len = 0; len <= 160; ++len) {
        for (unsigned off = 0; off < 4; ++off) {
            telemetry_seg_t seg = { raw + off, len };
            for (unsigned out_off = 0; out_off < 4; ++out_off) {
                check_span_with_out(&seg, 1, 64, false, out_off, false);
                check_span_with_out(&seg, 1, 64, true,  out_off, false);
            }
        }
    }

    // Verify max_out truncation at every boundary 0..40 for a 160-word segment.
    for (unsigned max_out = 0; max_out <= 40; ++max_out) {
        for (unsigned off = 0; off < 4; ++off) {
            telemetry_seg_t seg = { raw + off, 160u };
            check_span(&seg, 1, max_out);
        }
    }
}

static void test_dma_seams_and_full_spans(void) {
    // Realistic 3-bank 16384-word ring buffers (mirroring esp_sdr_rx_span.c).
    enum { RING = 16384, SPAN_COUNT = 25600, MAX_OUT = 3200 };
    static _Alignas(16) uint32_t bank[3][RING];
    for (unsigned b = 0; b < 3; ++b) {
        for (unsigned i = 0; i < RING; ++i) bank[b][i] = xorshift32();
    }

    // 1. Realistic ESP-SDR span layouts (up to 5 segments: 2*3 - 1) across varied
    // ring start indices and late bank switches.
    const uint32_t starts[] = {
        0, 1, 2, 3, 4, 7, 15, 16, 1021, 1022, 1023, 1024, 1025, 1026, 1027,
        4095, 8193, 15357, 15358, 15359, 15360, 16381, 16382, 16383
    };
    const uint32_t lates[] = { 0, 1, 2, 3, 4, 5, 6, 7, 13, 31, 64, 255, 767 };
    for (unsigned si = 0; si < sizeof(starts) / sizeof(*starts); ++si) {
        for (unsigned li = 0; li < sizeof(lates) / sizeof(*lates); ++li) {
            uint32_t s0 = starts[si];
            uint32_t n0 = 15360u + lates[li];
            uint32_t s1 = (s0 + n0) & (RING - 1u);
            uint32_t n1 = SPAN_COUNT - 15360u; // mirrors esp_sdr_rx_span.c last=10240
            // Split each bank visit at ring wrap into 1 or 2 segments (up to 4 segs).
            telemetry_seg_t segs[5];
            unsigned nsegs = 0;
            uint32_t from = s0, rem = n0;
            while (rem) {
                uint32_t n = rem < RING - from ? rem : RING - from;
                segs[nsegs++] = (telemetry_seg_t){ bank[0] + from, n };
                rem -= n;
                from = 0;
            }
            from = s1;
            rem = n1;
            while (rem) {
                uint32_t n = rem < RING - from ? rem : RING - from;
                segs[nsegs++] = (telemetry_seg_t){ bank[1] + from, n };
                rem -= n;
                from = 0;
            }
            check_span(segs, nsegs, MAX_OUT);
        }
    }

    // 2. Pathological tiny/zero/short-tail multi-segment seams (1..5 segments)
    // exercising every skip value 0..7 and multi-segment skip-over.
    const uint32_t lens[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 11, 27, 28, 29, 30, 31, 32, 33, 35, 63, 64 };
    const unsigned nlens = (unsigned)(sizeof(lens) / sizeof(*lens));
    for (unsigned i = 0; i < nlens; ++i) {
        for (unsigned j = 0; j < nlens; ++j) {
            telemetry_seg_t segs[3] = {
                { bank[0] + (i & 3u), lens[i] },
                { bank[1] + (j & 3u), lens[j] },
                { bank[2] + ((i + j) & 3u), lens[(i + j) % nlens] },
            };
            check_span(segs, 3, MAX_OUT);
        }
    }

    // 3. Randomized 1..5 segment fuzzing with arbitrary alignments, lengths, and max_out.
    for (unsigned trial = 0; trial < 2000; ++trial) {
        unsigned nsegs = 1u + (xorshift32() % 5u);
        telemetry_seg_t segs[5];
        for (unsigned s = 0; s < nsegs; ++s) {
            unsigned b = s % 3u;
            unsigned off = xorshift32() % 1024u;
            unsigned len;
            unsigned kind = xorshift32() % 4u;
            if (kind == 0)      len = xorshift32() % 16u;
            else if (kind == 1) len = 24u + (xorshift32() % 48u);
            else if (kind == 2) len = xorshift32() % 600u;
            else                len = xorshift32() % 8000u;
            if (off + len > RING) len = RING - off;
            segs[s] = (telemetry_seg_t){ bank[b] + off, len };
        }
        unsigned max_out = (trial % 5u == 0u) ? (xorshift32() % 128u) : MAX_OUT;
        unsigned out_off = xorshift32() & 3u;
        bool inv = (xorshift32() & 1u) != 0u;
        check_span_with_out(segs, nsegs, max_out, inv, out_off, false);
    }

    // 4. Empty span (0 segments).
    check_span(NULL, 0, MAX_OUT);
}

int main(void) {
    test_extremes();
    test_lengths_and_short_tails();
    test_dma_seams_and_full_spans();

    // Ensure both PIE paths were heavily exercised.
    assert(g_pie_aligned_iters > 100000);
    assert(g_pie_unaligned_iters > 100000);

    printf("telemetry filter differential tests passed: %llu cases "
           "(PIE sim: %llu aligned + %llu unaligned 4-output iters)\n",
           (unsigned long long)g_cases_checked,
           (unsigned long long)g_pie_aligned_iters,
           (unsigned long long)g_pie_unaligned_iters);
    return 0;
}

// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#if defined(__has_include)
#if __has_include("channel_filter.h")
#include "channel_filter.h"
#else
typedef struct {
    int16_t re, im;
} iq16_t;
#endif
#else
#include "channel_filter.h"
#endif

#if defined(ESP_PLATFORM)
#include "sdkconfig.h"
#include "esp_attr.h"
#else
#ifndef IRAM_ATTR
#define IRAM_ATTR
#endif
#ifndef DRAM_ATTR
#define DRAM_ATTR
#endif
#endif

#if defined(__XTENSA__) && defined(CONFIG_IDF_TARGET_ESP32S3)
#define TELEMETRY_FILTER_USE_PIE 1
#else
#define TELEMETRY_FILTER_USE_PIE 0
#endif

typedef struct {
    const uint32_t *words;
    uint32_t count;
} telemetry_seg_t;

static inline int32_t telemetry_rx_i(uint32_t word) {
    return (int32_t)(word << 12) >> 22;
}

static inline int32_t telemetry_rx_q(uint32_t word) {
    return (int32_t)(word << 22) >> 22;
}

static inline __attribute__((always_inline)) void telemetry_scalar_group(
    const uint32_t *g, iq16_t *dst, unsigned *peak, bool invert_im)
{
    uint32_t a = g[0], b = g[1], c = g[2], d = g[3];
    int32_t re = telemetry_rx_i(a) + telemetry_rx_q(b)
               - telemetry_rx_i(c) - telemetry_rx_q(d);
    int32_t im = telemetry_rx_q(a) - telemetry_rx_i(b)
               - telemetry_rx_q(c) + telemetry_rx_i(d);
    if (invert_im) im = -im;
    dst->re = (int16_t)re;
    dst->im = (int16_t)im;
    unsigned are = (unsigned)(re < 0 ? -re : re);
    unsigned aim = (unsigned)(im < 0 ? -im : im);
    unsigned pk = *peak;
    if (are > pk) pk = are;
    if (aim > pk) pk = aim;
    *peak = pk;
}

static inline __attribute__((always_inline)) void telemetry_scalar_short(
    uint32_t a, iq16_t *dst, unsigned *peak, bool invert_im)
{
    int32_t re = telemetry_rx_i(a);
    int32_t im = telemetry_rx_q(a);
    if (invert_im) im = -im;
    dst->re = (int16_t)re;
    dst->im = (int16_t)im;
    unsigned are = (unsigned)(re < 0 ? -re : re);
    unsigned aim = (unsigned)(im < 0 ? -im : im);
    unsigned pk = *peak;
    if (are > pk) pk = are;
    if (aim > pk) pk = aim;
    *peak = pk;
}

#if TELEMETRY_FILTER_USE_PIE

// Kept in internal DRAM so ee.vldbc.32.ip never stalls on flash DROM cache.
// k[0] = 0x00080200 flips bit 19 (I sign) and bit 9 (Q sign) to map [-512,511] -> [0,1023].
// k[1] = 0x000003FF extracts the 10-bit biased field (upper bits 31:20 ignored).
// The +512 bias cancels identically in (A - C) and (B - D), and masking after
// ee.vsr.32 by SAR=10 makes the result independent of arithmetic vs logical right shift.
static DRAM_ATTR const uint32_t telemetry_pie_consts[2] = { 0x00080200u, 0x000003FFu };

#define TELEMETRY_PIE_LOAD_ALIGNED \
    "ee.vld.128.ip     q0, %[p], 32\n\t" \
    "ee.vld.128.ip     q1, %[p], 32\n\t" \
    "ee.vld.128.ip     q2, %[p], 32\n\t" \
    "ee.vldbc.32.ip    q4, %[k], 4\n\t"  \
    "ee.vld.128.ip     q3, %[p], 32\n\t" \
    "ee.xorq           q0, q0, q4\n\t"   \
    "ee.xorq           q1, q1, q4\n\t"   \
    "ee.xorq           q2, q2, q4\n\t"   \
    "ee.xorq           q3, q3, q4\n\t"   \
    "ee.vunzip.32      q0, q1\n\t"       \
    "ee.vunzip.32      q2, q3\n\t"

#define TELEMETRY_PIE_LOAD_UNALIGNED \
    "ee.ld.128.usar.ip q0, %[p], 16\n\t" \
    "ee.ld.128.usar.ip q5, %[p], 16\n\t" \
    "ee.vldbc.32.ip    q4, %[k], 4\n\t"  \
    "ee.src.q.ld.ip    q1, %[p], 16, q0, q5\n\t" \
    "ee.ld.128.usar.ip q5, %[p], 16\n\t" \
    "ee.xorq           q0, q0, q4\n\t"   \
    "ee.src.q.ld.ip    q2, %[p], 16, q1, q5\n\t" \
    "ee.ld.128.usar.ip q5, %[p], 16\n\t" \
    "ee.xorq           q1, q1, q4\n\t"   \
    "ee.src.q.ld.ip    q3, %[p], 16, q2, q5\n\t" \
    "ee.ld.128.usar.ip q5, %[p], 16\n\t" \
    "ee.xorq           q2, q2, q4\n\t"   \
    "ee.src.q          q3, q3, q5\n\t"   \
    "ee.vunzip.32      q0, q1\n\t"       \
    "ee.xorq           q3, q3, q4\n\t"   \
    "ee.vunzip.32      q2, q3\n\t"

#define TELEMETRY_PIE_LOOP(LOAD_AND_UNZIP1, SUB_IM) \
    do { \
        _Alignas(16) int16_t buf[8]; \
        const uint32_t *kp = telemetry_pie_consts; \
        int16_t *bp = buf; \
        asm volatile( \
            "ssai              10\n\t" \
            "ee.zero.q         q6\n\t" \
            "ee.zero.q         q7\n\t" \
            "loopnez           %[n4], 1f\n\t" \
            LOAD_AND_UNZIP1 \
            "ee.vunzip.32      q0, q2\n\t" \
            "ee.vunzip.32      q1, q3\n\t" \
            "ee.vldbc.32.ip    q5, %[k], -4\n\t" \
            "ee.vst.128.ip     q3, %[buf], 0\n\t" \
            "ee.andq           q4, q0, q5\n\t" \
            "ee.andq           q3, q2, q5\n\t" \
            "ee.vsubs.s32      q4, q4, q3\n\t" \
            "ee.vsr.32         q0, q0\n\t" \
            "ee.vsr.32         q2, q2\n\t" \
            "ee.andq           q0, q0, q5\n\t" \
            "ee.andq           q2, q2, q5\n\t" \
            "ee.vsubs.s32      q0, q0, q2\n\t" \
            "ee.vld.128.ip     q3, %[buf], 0\n\t" \
            "ee.andq           q2, q1, q5\n\t" \
            "ee.vadds.s32      q0, q0, q2\n\t" \
            "ee.andq           q2, q3, q5\n\t" \
            "ee.vsubs.s32      q0, q0, q2\n\t" \
            "ee.vsr.32         q1, q1\n\t" \
            "ee.vsr.32         q3, q3\n\t" \
            "ee.andq           q1, q1, q5\n\t" \
            "ee.andq           q3, q3, q5\n\t" \
            "ee.vsubs.s32      q1, q1, q3\n\t" \
            SUB_IM \
            "ee.vzip.32        q0, q4\n\t" \
            "ee.vunzip.16      q0, q4\n\t" \
            "ee.vmax.s16       q6, q6, q0\n\t" \
            "ee.vmin.s16       q7, q7, q0\n\t" \
            "ee.vst.128.ip     q0, %[out], 16\n\t" \
            "1:\n\t" \
            "ee.zero.q         q0\n\t" \
            "ee.vsubs.s16      q7, q0, q7\n\t" \
            "ee.vmax.s16       q6, q6, q7\n\t" \
            "ee.vst.128.ip     q6, %[buf], 0\n\t" \
            : [p] "+&r"(p), [out] "+&r"(out), [k] "+&r"(kp) \
            : [n4] "r"(n4), [buf] "r"(bp) \
            : "memory" \
        ); \
        unsigned pk = *peak; \
        for (unsigned j = 0; j < 8u; ++j) { \
            unsigned v = (unsigned)buf[j]; \
            if (v > pk) pk = v; \
        } \
        *peak = pk; \
    } while (0)

static IRAM_ATTR __attribute__((noinline)) void telemetry_pie_aligned(
    const uint32_t *p, iq16_t *out, unsigned n4, bool invert_im, unsigned *peak)
{
    if (invert_im) {
        TELEMETRY_PIE_LOOP(TELEMETRY_PIE_LOAD_ALIGNED, "ee.vsubs.s32      q4, q1, q4\n\t");
    } else {
        TELEMETRY_PIE_LOOP(TELEMETRY_PIE_LOAD_ALIGNED, "ee.vsubs.s32      q4, q4, q1\n\t");
    }
}

static IRAM_ATTR __attribute__((noinline)) void telemetry_pie_unaligned(
    const uint32_t *p, iq16_t *out, unsigned n4, bool invert_im, unsigned *peak)
{
    if (invert_im) {
        TELEMETRY_PIE_LOOP(TELEMETRY_PIE_LOAD_UNALIGNED, "ee.vsubs.s32      q4, q1, q4\n\t");
    } else {
        TELEMETRY_PIE_LOOP(TELEMETRY_PIE_LOAD_UNALIGNED, "ee.vsubs.s32      q4, q4, q1\n\t");
    }
}

#elif defined(TELEMETRY_FILTER_SIM_PIE)
// Host test hook: caller defines telemetry_pie_aligned and telemetry_pie_unaligned
// to model the exact ESP32-S3 PIE instruction stream with alignment & bounds checks.
static void telemetry_pie_aligned(
    const uint32_t *p, iq16_t *out, unsigned n4, bool invert_im, unsigned *peak);
static void telemetry_pie_unaligned(
    const uint32_t *p, iq16_t *out, unsigned n4, bool invert_im, unsigned *peak);
#endif

static IRAM_ATTR __attribute__((noinline)) void telemetry_decimate_seg(
    const uint32_t *p, uint32_t len, unsigned *skip_io,
    iq16_t *out, unsigned *size_io, unsigned max_out,
    unsigned *peak_io, bool invert_im)
{
    unsigned size = *size_io;
    if (size >= max_out) return;
    unsigned at = *skip_io;
    if (at >= len) {
        *skip_io = at - len;
        return;
    }
    unsigned pk = *peak_io;

#if TELEMETRY_FILTER_USE_PIE || defined(TELEMETRY_FILTER_SIM_PIE)
    if (((uintptr_t)out & 3u) == 0u) {
        bool p_unaligned = (((uintptr_t)(p + at) & 15u) != 0u);
        // Align out+size to 16 bytes for ee.vst.128.ip. When p+at is unaligned,
        // also advance until at >= 3 so (p + at) & ~15 never reads before p[0].
        while (at < len && len - at > 3u && size < max_out &&
               ((((uintptr_t)(out + size) & 15u) != 0u) || (p_unaligned && at < 3u))) {
            telemetry_scalar_group(p + at, out + size, &pk, invert_im);
            ++size;
            at += 8u;
        }
        // Advancing at by multiples of 8 words (32 bytes) preserves (p + at) & 15.
        if (at < len && size < max_out && ((uintptr_t)(out + size) & 15u) == 0u) {
            uint32_t avail = len - at;
            unsigned rem4 = (max_out - size) >> 2;
            unsigned n4 = 0u;
            if (!p_unaligned) {
                // Aligned path reads up to at + 32*(n4 - 1) + 27 (< len iff avail >= 32*n4 - 4).
                if (avail >= 28u) n4 = (avail + 4u) >> 5;
            } else if (at >= 3u) {
                // Unaligned 16-byte loads read up to at + 32*(n4 - 1) + 30 (< len iff avail >= 32*n4 - 1).
                if (avail >= 31u) n4 = (avail + 1u) >> 5;
            }
            if (n4 > rem4) n4 = rem4;
            if (n4 != 0u) {
                if (!p_unaligned) {
                    telemetry_pie_aligned(p + at, out + size, n4, invert_im, &pk);
                } else {
                    telemetry_pie_unaligned(p + at, out + size, n4, invert_im, &pk);
                }
                at += n4 << 5;
                size += n4 << 2;
            }
        }
    }
#endif

    // Remaining complete 4-tap groups.
    while (at < len && len - at > 3u && size < max_out) {
        telemetry_scalar_group(p + at, out + size, &pk, invert_im);
        ++size;
        at += 8u;
    }
    // Short tail before a DMA seam (1..3 words left): b = c = d = 0.
    if (at < len && size < max_out) {
        telemetry_scalar_short(p[at], out + size, &pk, invert_im);
        ++size;
        at += 8u;
    }

    *size_io = size;
    *peak_io = pk;
    *skip_io = at - len;
}

static inline void telemetry_decimate_segs(
    const telemetry_seg_t *segs, unsigned nsegs,
    iq16_t *out, unsigned max_out, bool invert_im,
    unsigned *size_out, unsigned *peak_out)
{
    unsigned size = 0u, peak = 0u, skip = 0u;
    for (unsigned i = 0u; i < nsegs; ++i) {
        telemetry_decimate_seg(segs[i].words, segs[i].count, &skip,
                               out, &size, max_out, &peak, invert_im);
    }
    *size_out = size;
    *peak_out = peak;
}

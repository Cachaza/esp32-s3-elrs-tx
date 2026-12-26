// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <stdint.h>
#include <stdbool.h>
// 40 MS/s / 812500 chips/s = 640/13. 42.25 * 64 chips = 133120 samples.
// 9 is the minimum number of 16380-word banks. 84 cycles at 240 MHz = 14 samples.
enum { FRAME = 133120, BANKS = 9, SEAM = 14,
       STRIDE = (FRAME + SEAM + BANKS - 1) / BANKS, WORDS = STRIDE - SEAM,
       SEGMENTS = 43, PERIOD = (64 * 640 + 12) / 13 };
typedef struct {
    uint32_t chirp[2 * PERIOD], down[PERIOD];
    uint32_t end[SEGMENTS];
    const uint32_t *source[SEGMENTS];
} wave_t;
void wave_init(wave_t *w, bool positive);
void wave_packet(wave_t *w, const uint8_t data[8]);
void wave_bank(const wave_t *w, unsigned bank, uint32_t *dst);

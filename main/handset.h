// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "link.h"
enum { STALE_US = 4*SLOT_US }; // bench cutoff after one missed hop dwell
typedef struct { rc_t rc; int64_t at; } input_t;
void handset_init(void);
bool handset_fresh(input_t *in);
void handset_invert(bool invert);
void handset_stats(const uint8_t packet[8]);
void handset_return(bool enabled);
void fixture_start(bool drop);
void fixture_stop(void);
void fixture_once(const uint8_t *bytes);
void handset_data(const uint8_t *msg, unsigned len);
void fixture_pad(void);

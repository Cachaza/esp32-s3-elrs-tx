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
typedef enum { FIX_NORMAL=1, FIX_DROP, FIX_BAD_CRC, FIX_ALTERNATE, FIX_CYCLE } fixture_mode_t;
void fixture_start(fixture_mode_t mode, unsigned slots);
void fixture_stop(void);
void fixture_once(const uint8_t *bytes, unsigned len);
void handset_data(const uint8_t *msg, unsigned len);
void fixture_pad(void);

// LINKSTATS can finish a sensor message. The single-entry reply queue
// must receive only one write for that packet.
static inline void handset_reply(const uint8_t packet[8], const uint8_t *frame, unsigned len) {
    if (len) handset_data(frame,len);
    else if ((packet[0]&3)==0) handset_stats(packet);
}
